#include "umbra/player/source_router.h"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "penumbra/interface/crypto_provider.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/http_transport.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/shared_bytes.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/interface/stream_provider.h"
#include "umbra/abr/bandwidth_estimator.h"
#include "umbra/base/error_catalogue.h"
#include "umbra/base/error_detail.h"
#include "umbra/base/status.h"
#include "umbra/base/task_runner.h"
#include "umbra/base/url_redactor.h"
#include "umbra/demux/demuxer.h"
#include "umbra/demux/fallback_policy.h"
#include "umbra/fetch/backoff.h"
#include "umbra/fetch/error_classifier.h"
#include "umbra/manifest/dash_mpd_parser.h"
#include "umbra/manifest/hls_parser.h"
#include "umbra/manifest/ids.h"
#include "umbra/manifest/presentation.h"
#include "umbra/manifest/segment.h"
#include "umbra/manifest/segment_index.h"
#include "umbra/pipeline/adaptive_source.h"
#include "umbra/pipeline/cmcd_options.h"
#include "umbra/pipeline/elementary_stream_source.h"
#include "umbra/pipeline/fallback_source.h"
#include "umbra/pipeline/open_rejection.h"
#include "umbra/pipeline/progressive_source.h"
#include "umbra/pipeline/sample_source.h"
#include "umbra/player/dash_text_loader.h"
#include "umbra/player/hls_text_refresher.h"
#include "umbra/player/language_preferences.h"
#include "umbra/player/text_track.h"
#include "umbra/player/text_track_routing.h"
#include "umbra/player/timed_metadata.h"
#include "umbra/settings/settings_keys.h"
#include "umbra/settings/store.h"
#include "umbra/source/buffered_reader.h"
#include "umbra/source/byte_stream_data_source.h"
#include "umbra/source/cmcd.h"
#include "umbra/source/data_source.h"
#include "umbra/source/local_file_transport.h"
#include "umbra/source/protocol_options.h"
#include "umbra/source/read_request.h"
#include "umbra/source/scheme_registry.h"
#include "umbra/source/source_resolver.h"
#include "umbra/source/source_type.h"
#include "umbra/source/source_type_detector.h"
#include "umbra/source/url.h"
#include "umbra/text/cea_decoder.h"

namespace umbra::player::internal {
namespace {

constexpr size_t kMaxManifestBytes = size_t{16} * 1024 * 1024;

base::ErrorDetail ErrorFor(const absl::Status& status) {
  absl::StatusOr<std::optional<base::ErrorDetail>> attached =
      base::GetErrorDetail(status);
  if (attached.ok() && attached->has_value()) {
    base::ErrorDetail detail = **std::move(attached);
    detail.severity = base::ErrorSeverity::kFatal;
    detail.context.insert_or_assign(
        "status", std::string(absl::StatusCodeToString(status.code())));
    return detail;
  }
  base::ErrorCode code = base::ErrorCode::kSourceReadFailed;
  switch (status.code()) {
    case absl::StatusCode::kNotFound:
      code = base::ErrorCode::kSourceNotFound;
      break;
    case absl::StatusCode::kPermissionDenied:
      code = base::ErrorCode::kSourceAccessDenied;
      break;
    case absl::StatusCode::kInvalidArgument:
    case absl::StatusCode::kFailedPrecondition:
      code = base::ErrorCode::kManifestInvalid;
      break;
    default:
      break;
  }
  const base::ErrorCatalogueEntry* entry = base::FindError(code);
  assert(entry != nullptr);
  return {code,
          entry->category,
          entry->severity,
          entry->retryable,
          {{"status", std::string(absl::StatusCodeToString(status.code()))}},
          nullptr};
}

class RejectedSource final : public pipeline::SampleSource {
 public:
  explicit RejectedSource(base::ErrorDetail detail)
      : detail_(std::move(detail)) {}

  [[nodiscard]] std::optional<base::ErrorDetail> Rejection() const override {
    return detail_;
  }
  void Open(std::shared_ptr<pipeline::SampleSink> sink) override {
    sink->OnOpenFailed(detail_);
  }
  void RequestSamples(penumbra::SeekTicket ticket, uint32_t track_id,
                      size_t max_samples) override {
    static_cast<void>(ticket);
    static_cast<void>(track_id);
    static_cast<void>(max_samples);
  }
  [[nodiscard]] pipeline::SeekPoint ResolveSeek(
      penumbra::MediaTime position, pipeline::SeekMode mode,
      pipeline::FastSeekSnap snap) const override {
    static_cast<void>(mode);
    static_cast<void>(snap);
    return {.presentation_time = position, .decode_time = position};
  }
  void Seek(penumbra::SeekTicket ticket,
            penumbra::MediaTime decode_position) override {
    static_cast<void>(ticket);
    static_cast<void>(decode_position);
  }
  void Close() override {}

 private:
  base::ErrorDetail detail_;
};

class RoutedSource final : public pipeline::SampleSource {
 public:
  RoutedSource(source::ResolvedSource resolved, TextTrackList* text_tracks,
               TextTrackRoutingOptions text_options,
               TextTrackUrlLoader text_track_loader,
               std::shared_ptr<base::SequencedTaskRunner> runner,
               std::shared_ptr<penumbra::HttpTransport> transport,
               std::shared_ptr<const base::UrlRedactor> redactor,
               std::vector<std::string> preferred_languages,
               bool prefer_descriptions, pipeline::CmcdOptions cmcd,
               std::size_t max_mpd_bytes,
               std::optional<settings::Snapshot> load_settings,
               std::shared_ptr<const penumbra::CapabilityProvider> capabilities,
               std::shared_ptr<abr::BandwidthEstimator> bandwidth_estimator,
               std::shared_ptr<penumbra::CryptoProvider> crypto,
               std::shared_ptr<pipeline::FallbackSlot> fallback)
      : impl_(std::make_shared<Impl>(
            std::move(resolved), text_tracks, std::move(text_options),
            std::move(text_track_loader), std::move(runner),
            std::move(transport), std::move(redactor),
            std::move(preferred_languages), prefer_descriptions,
            std::move(cmcd), max_mpd_bytes, std::move(load_settings),
            std::move(capabilities), std::move(bandwidth_estimator),
            std::move(crypto), std::move(fallback))) {}

  ~RoutedSource() override { Close(); }
  RoutedSource(const RoutedSource&) = delete;
  RoutedSource& operator=(const RoutedSource&) = delete;
  void Open(std::shared_ptr<pipeline::SampleSink> sink) override {
    impl_->Open(std::move(sink));
  }
  void RequestSamples(penumbra::SeekTicket ticket, uint32_t track_id,
                      size_t max_samples) override {
    impl_->RequestSamples(ticket, track_id, max_samples);
  }
  [[nodiscard]] bool SelectAudioTrack(std::string_view id) override {
    return impl_->SelectAudioTrack(id);
  }
  [[nodiscard]] bool SelectVideoTrack(std::string_view id) override {
    return impl_->SelectVideoTrack(id);
  }
  [[nodiscard]] bool ClearVideoTrackSelection() override {
    return impl_->ClearVideoTrackSelection();
  }
  [[nodiscard]] size_t QueuedVideoContinuation() const override {
    return impl_->QueuedVideoContinuation();
  }
  [[nodiscard]] bool CanRefetch() const override { return impl_->CanRefetch(); }
  [[nodiscard]] bool RestartTrack(
      penumbra::SeekTicket ticket, uint32_t track_id,
      const pipeline::TrackRestart& window) override {
    return impl_->RestartTrack(ticket, track_id, window);
  }
  [[nodiscard]] pipeline::VideoReplacement VideoReplacementBelow(
      int32_t height) override {
    return impl_->VideoReplacementBelow(height);
  }
  [[nodiscard]] std::string SelectedAudioTrackId() const override {
    return impl_->SelectedAudioTrackId();
  }
  [[nodiscard]] std::string SelectedVideoTrackId() const override {
    return impl_->SelectedVideoTrackId();
  }
  [[nodiscard]] std::optional<penumbra::TransportStatistics>
  GetTransportStatistics() const override {
    return impl_->GetTransportStatistics();
  }
  [[nodiscard]] std::optional<absl::Time> DateAt(
      penumbra::MediaTime position) const override {
    return impl_->DateAt(position);
  }
  [[nodiscard]] std::optional<absl::Time> TimelineStartDate() const override {
    return impl_->TimelineStartDate();
  }
  [[nodiscard]] pipeline::SeekPoint ResolveSeek(
      penumbra::MediaTime position, pipeline::SeekMode mode,
      pipeline::FastSeekSnap snap) const override {
    return impl_->ResolveSeek(position, mode, snap);
  }
  [[nodiscard]] bool ScansForAccessPoints() const override {
    return impl_->ScansForAccessPoints();
  }
  [[nodiscard]] bool ResolveSeekByScanning(
      penumbra::MediaTime position, pipeline::FastSeekSnap snap,
      std::function<void(pipeline::SeekPoint)> resolved) override {
    return impl_->ResolveSeekByScanning(position, snap, std::move(resolved));
  }
  void Seek(penumbra::SeekTicket ticket,
            penumbra::MediaTime decode_position) override {
    impl_->Seek(ticket, decode_position);
  }
  void Close() override { impl_->Close(); }

 private:
  class Impl final : public pipeline::ProgressiveTextObserver,
                     public std::enable_shared_from_this<Impl> {
   public:
    Impl(source::ResolvedSource resolved, TextTrackList* text_tracks,
         TextTrackRoutingOptions text_options,
         TextTrackUrlLoader text_track_loader,
         std::shared_ptr<base::SequencedTaskRunner> runner,
         std::shared_ptr<penumbra::HttpTransport> transport,
         std::shared_ptr<const base::UrlRedactor> redactor,
         std::vector<std::string> preferred_languages, bool prefer_descriptions,
         pipeline::CmcdOptions cmcd, std::size_t max_mpd_bytes,
         std::optional<settings::Snapshot> load_settings,
         std::shared_ptr<const penumbra::CapabilityProvider> capabilities,
         std::shared_ptr<abr::BandwidthEstimator> bandwidth_estimator,
         std::shared_ptr<penumbra::CryptoProvider> crypto,
         std::shared_ptr<pipeline::FallbackSlot> fallback)
        : resolved_(std::move(resolved)),
          text_tracks_(text_tracks),
          text_options_(std::move(text_options)),
          text_track_loader_(std::move(text_track_loader)),
          runner_(std::move(runner)),
          transport_(std::move(transport)),
          redactor_(std::move(redactor)),
          preferred_languages_(std::move(preferred_languages)),
          prefer_descriptions_(prefer_descriptions),
          cmcd_(std::move(cmcd)),
          cmcd_session_id_(cmcd_.enabled ? source::NewCmcdSessionId()
                                         : std::string()),
          max_mpd_bytes_(max_mpd_bytes),
          load_settings_(std::move(load_settings)),
          capabilities_(std::move(capabilities)),
          bandwidth_estimator_(std::move(bandwidth_estimator)),
          crypto_(std::move(crypto)),
          fallback_(std::move(fallback)),
          fallback_policy_(load_settings_.has_value()
                               ? load_settings_->Get(settings::kDemuxFfmpegMode)
                               : settings::DemuxFfmpegMode::kFallback,
                           fallback_ != nullptr) {
      if (resolved_.url.scheme == "file" && resolved_.byte_stream != nullptr &&
          transport_ != nullptr) {
        transport_ = std::make_shared<source::LocalFileTransport>(
            resolved_.byte_stream, std::move(transport_), runner_);
      }
      if (load_settings_.has_value()) {
        fetch::BackoffPolicy policy;
        policy.max_attempts = static_cast<int>(
            load_settings_->Get(settings::kNetworkRetryMaxAttempts));
        policy.initial_backoff =
            load_settings_->Get(settings::kNetworkRetryInitialBackoffMs);
        policy.max_backoff =
            load_settings_->Get(settings::kNetworkRetryMaxBackoffMs);
        backoff_ = policy;
      }
    }

    void Open(std::shared_ptr<pipeline::SampleSink> sink) {
      sink_ = std::move(sink);
      StartOpen();
    }

    void StartElementaryOpen() {
      penumbra::ElementaryStreamRequest request{.url = resolved_.url.ToString(),
                                                .credential = std::nullopt,
                                                .options = {}};
      if (resolved_.credential.has_value()) {
        request.credential = resolved_.credential->credential;
      }
      if (resolved_.url.scheme.has_value()) {
        request.options = source::ProtocolRequestOptions(
            *resolved_.url.scheme, settings::GetRegistry(),
            load_settings_.has_value() ? &*load_settings_ : nullptr,
            resolved_.options);
      }
      auto created = pipeline::ElementaryStreamSource::Create(
          resolved_.elementary_stream, std::move(request), runner_, redactor_);
      if (!created.ok()) {
        Fail(created.status());
        return;
      }
      active_ = std::move(*created);
      active_->Open(sink_);
    }

    void StartOpen() {
      if (!closed_ &&
          resolved_.kind == source::ProviderKind::kElementaryStream &&
          resolved_.elementary_stream != nullptr) {
        StartElementaryOpen();
        return;
      }
      if (closed_ || resolved_.kind != source::ProviderKind::kByteStream ||
          resolved_.byte_stream == nullptr) {
        Fail(absl::UnimplementedError("source provider is unsupported"));
        return;
      }
      penumbra::ByteStreamRequest request;
      request.url = resolved_.url.ToString();
      if (resolved_.credential.has_value()) {
        request.credential = resolved_.credential->credential;
      }
      if (resolved_.url.scheme.has_value()) {
        request.options = source::ProtocolRequestOptions(
            *resolved_.url.scheme, settings::GetRegistry(),
            load_settings_.has_value() ? &*load_settings_ : nullptr,
            resolved_.options);
      }
      if (const absl::Status status = AddManifestCmcd(request); !status.ok()) {
        Fail(status);
        return;
      }
      const std::weak_ptr<Impl> weak = shared_from_this();
      open_request_ = source::ByteStreamDataSource::Open(
          resolved_.byte_stream, std::move(request), runner_, redactor_,
          ByteStreamOptions(),
          [weak](absl::StatusOr<std::shared_ptr<source::DataSource>> result) {
            if (const auto self = weak.lock()) {
              self->OnDataSource(std::move(result));
            }
          });
    }

    source::ByteStreamDataSourceOptions ByteStreamOptions() const {
      source::ByteStreamDataSourceOptions options;
      if (!resolved_.url.scheme.has_value() ||
          !source::ReconnectsLiveStream(*resolved_.url.scheme)) {
        return options;
      }
      options.partial_reads = true;
      if (!load_settings_.has_value()) {
        return options;
      }
      options.reconnect.max_attempts = static_cast<int>(
          load_settings_->Get(settings::kNetworkProtocolReconnectMaxAttempts));
      options.reconnect.initial_backoff =
          load_settings_->Get(settings::kNetworkProtocolReconnectBackoffMs);
      return options;
    }

    bool ScheduleOpenRetry(const absl::Status& status) {
      if (closed_ || !backoff_.has_value() ||
          open_retries_ >= backoff_->max_attempts ||
          fetch::ClassifyFailure(status, std::nullopt,
                                 fetch::LivePosition::kNotLive, *backoff_)
                  .action != fetch::RecoveryAction::kRetry) {
        return false;
      }
      if (jitter_ == nullptr) {
        jitter_ = std::make_unique<fetch::SeededJitter>(std::random_device{}());
      }
      const absl::Duration delay =
          fetch::BackoffDelay(*backoff_, open_retries_, *jitter_);
      ++open_retries_;
      DiscardOpenAttempt();
      const std::weak_ptr<Impl> weak = shared_from_this();
      return runner_->PostDelayedTask(
          [weak]() {
            if (const auto self = weak.lock(); self && !self->closed_) {
              self->StartOpen();
            }
          },
          delay);
    }

    void FailOrRetryOpen(const absl::Status& status) {
      if (!ScheduleOpenRetry(status)) {
        Fail(status);
      }
    }

    void DiscardOpenAttempt() {
      if (open_request_ != nullptr) {
        open_request_->Cancel();
        open_request_.reset();
      }
      if (detector_ != nullptr) {
        detector_->Cancel();
        detector_.reset();
      }
      if (read_request_ != nullptr) {
        read_request_->Cancel();
        read_request_.reset();
      }
      if (reader_ != nullptr) {
        reader_->Close();
        reader_.reset();
      }
      if (data_source_ != nullptr) {
        data_source_->Close();
        data_source_.reset();
      }
    }

    [[nodiscard]] std::optional<source::CmcdStreamingFormat>
    ManifestFormatFromExtension() const {
      if (!resolved_.url.scheme.has_value() ||
          (*resolved_.url.scheme != "http" &&
           *resolved_.url.scheme != "https")) {
        return std::nullopt;
      }
      const std::string extension = resolved_.url.PathExtension();
      if (extension == "mpd") {
        return source::CmcdStreamingFormat::kDash;
      }
      if (extension == "m3u8" || extension == "m3u") {
        return source::CmcdStreamingFormat::kHls;
      }
      return std::nullopt;
    }

    absl::Status AddManifestCmcd(penumbra::ByteStreamRequest& request) {
      if (!cmcd_.enabled) {
        return absl::OkStatus();
      }
      const auto format = ManifestFormatFromExtension();
      if (!format.has_value()) {
        return absl::OkStatus();
      }
      source::CmcdData data;
      data.object_type = source::CmcdObjectType::kManifest;
      data.streaming_format = format;
      data.session_id = cmcd_session_id_;
      data.startup = true;
      if (!cmcd_.content_id.empty()) {
        data.content_id = cmcd_.content_id;
      }
      if (cmcd_.query) {
        auto query = source::SerializeCmcdQuery(data);
        if (!query.ok()) {
          return query.status();
        }
        if (absl::Status status = source::AddCmcdQuery(request.url, *query);
            !status.ok()) {
          return status;
        }
        injected_cmcd_ = std::move(*query);
        return absl::OkStatus();
      }
      auto headers = source::SerializeCmcdHeaders(data);
      if (!headers.ok()) {
        return headers.status();
      }
      for (auto& [name, value] : *headers) {
        request.headers.push_back(
            {.name = std::move(name), .value = std::move(value)});
      }
      return absl::OkStatus();
    }

    void OnDataSource(
        absl::StatusOr<std::shared_ptr<source::DataSource>> result) {
      open_request_.reset();
      if (closed_) {
        if (result.ok()) {
          (*result)->Close();
        }
        return;
      }
      if (!result.ok()) {
        FailOrRetryOpen(result.status());
        return;
      }
      data_source_ = std::move(*result);
      source::SniffHints hints;
      hints.extension = resolved_.url.PathExtension();
      hints.content_type = data_source_->Info().content_type;
      auto created = source::BufferedReader::Create(
          data_source_, runner_,
          {.read_ahead_bytes = kMaxManifestBytes,
           .chunk_bytes = source::kDefaultChunkBytes});
      if (!created.ok()) {
        Fail(created.status());
        return;
      }
      reader_ = std::shared_ptr<source::BufferedReader>(std::move(*created));
      detector_ = std::make_unique<source::SourceTypeDetector>(reader_.get(),
                                                               redactor_);
      const std::weak_ptr<Impl> weak = shared_from_this();
      detector_->Start(std::move(hints),
                       [weak](absl::StatusOr<source::DetectedType> type) {
                         if (const auto self = weak.lock()) {
                           self->OnDetected(std::move(type));
                         }
                       });
    }

    void OnDetected(absl::StatusOr<source::DetectedType> detected) {
      if (closed_) {
        return;
      }
      if (!detected.ok()) {
        if (detected.status().code() == absl::StatusCode::kUnimplemented &&
            FallbackUsable()) {
          ProbeFallback([this, status = detected.status()](bool accepted) {
            if (fallback_policy_.ChooseFirst({.has_own_parser = false,
                                              .slot_accepts = accepted,
                                              .progressive = true}) ==
                demux::ParserChoice::kFallback) {
              OpenFallback(false);
              return;
            }
            FailOrRetryOpen(status);
          });
          return;
        }
        FailOrRetryOpen(detected.status());
        return;
      }
      if (detected->type == source::SourceType::kHls ||
          detected->type == source::SourceType::kDash) {
        ReadManifest(detected->type);
        return;
      }
      const source::SourceType type = detected->type;
      if (own_rejection_.has_value()) {
        ProbeFallback(
            [this, type](bool accepted) { RetryWithFallback(type, accepted); });
        return;
      }
      if (FallbackUsable() && !slot_rejected_ &&
          fallback_policy_.Mode() == settings::DemuxFfmpegMode::kPrefer) {
        ProbeFallback([this](bool accepted) {
          if (fallback_policy_.ChooseFirst({.has_own_parser = true,
                                            .slot_accepts = accepted,
                                            .progressive = true}) ==
              demux::ParserChoice::kFallback) {
            OpenFallback(true);
            return;
          }
          OpenProgressive();
        });
        return;
      }
      OpenProgressive();
    }

    [[nodiscard]] bool FallbackUsable() const {
      return fallback_ != nullptr &&
             fallback_policy_.Mode() != settings::DemuxFfmpegMode::kOff;
    }

    [[nodiscard]] std::string FallbackNameHint() const {
      const std::string extension = resolved_.url.PathExtension();
      return extension.empty() ? std::string()
                               : absl::StrCat("source.", extension);
    }

    void ProbeFallback(std::function<void(bool)> decided) {
      const std::weak_ptr<Impl> weak = shared_from_this();
      read_request_ =
          reader_->Read(0, source::kSniffBytes,
                        [weak, decided = std::move(decided)](
                            absl::StatusOr<penumbra::SharedBytes> window) {
                          const auto self = weak.lock();
                          if (!self || self->closed_) {
                            return;
                          }
                          self->read_request_.reset();
                          if (!window.ok()) {
                            self->FailOrRetryOpen(window.status());
                            return;
                          }
                          decided(self->fallback_->Accepts(
                              window->span(), self->FallbackNameHint()));
                        });
    }

    void RetryWithFallback(source::SourceType type, bool accepted) {
      if (!own_rejection_.has_value()) {
        return;
      }
      if (fallback_policy_.ChooseAfterOwnRejection(
              own_rejection_->first, false, source::SourceTypeName(type),
              {.has_own_parser = true,
               .slot_accepts = accepted,
               .progressive = true}) == demux::ParserChoice::kFallback) {
        OpenFallback(false);
        return;
      }
      if (sink_ != nullptr) {
        sink_->OnOpenFailed(own_rejection_->second);
      }
      Close();
    }

    std::shared_ptr<source::BufferedReader> HandOverReader() {
      if (data_source_->Info().seekable) {
        reader_->Release();
        if (!siblings_discovered_) {
          siblings_discovered_ = true;
          DiscoverSiblings();
        }
        return nullptr;
      }
      if (data_source_->Info().partial_reads) {
        reader_->DeliverAvailableBytes();
      }
      return reader_;
    }

    void Reopen() {
      const std::weak_ptr<Impl> weak = shared_from_this();
      runner_->PostTask([weak] {
        const auto self = weak.lock();
        if (!self || self->closed_) {
          return;
        }
        if (self->active_ != nullptr) {
          self->active_->Close();
          self->active_.reset();
        }
        self->DiscardOpenAttempt();
        self->StartOpen();
      });
    }

    void OpenFallback(bool own_parser_available) {
      const std::weak_ptr<Impl> weak = shared_from_this();
      pipeline::OpenRejectionHandler on_rejected;
      if (own_parser_available) {
        on_rejected = [weak](const absl::Status&, const base::ErrorDetail&) {
          const auto self = weak.lock();
          if (!self || self->closed_) {
            return false;
          }
          self->slot_rejected_ = true;
          static_cast<void>(self->fallback_policy_.ChooseAfterSlotRejection(
              {.has_own_parser = true,
               .slot_accepts = false,
               .progressive = true}));
          self->Reopen();
          return true;
        };
      }
      auto shared_reader = HandOverReader();
      active_ =
          fallback_->CreateSource(data_source_, std::move(shared_reader),
                                  FallbackNameHint(), std::move(on_rejected));
      active_->Open(sink_);
    }

    void OpenProgressive() {
      auto shared_reader = HandOverReader();
      auto created = pipeline::ProgressiveSource::Create(
          data_source_, runner_, redactor_,
          {.extension = resolved_.url.PathExtension(),
           .content_type = data_source_->Info().content_type},
          {}, shared_from_this(), std::move(shared_reader), capabilities_);
      if (!created.ok()) {
        Fail(created.status());
        return;
      }
      if (FallbackUsable() && !slot_rejected_) {
        const std::weak_ptr<Impl> weak = shared_from_this();
        (*created)->SetOpenRejectionHandler(
            [weak](const absl::Status& status,
                   const base::ErrorDetail& detail) {
              const auto self = weak.lock();
              if (!self || self->closed_ || self->own_rejection_.has_value()) {
                return false;
              }
              self->own_rejection_.emplace(status, detail);
              self->Reopen();
              return true;
            });
      }
      active_ = std::move(*created);
      active_->Open(sink_);
    }

    void OnFontAttachments(std::vector<penumbra::SharedBytes> fonts) override {
      if (!closed_ && text_options_.caption_fonts != nullptr) {
        text_options_.caption_fonts->attachments =
            std::make_shared<const std::vector<penumbra::SharedBytes>>(
                std::move(fonts));
      }
    }

    void OnTextStreams(std::vector<penumbra::StreamInfo> streams) override {
      if (text_tracks_ == nullptr) {
        for (const penumbra::StreamInfo& stream : streams) {
          if (stream.type() != penumbra::StreamType::kText) {
            source_languages_[stream.track_id] = stream.language;
          }
        }
        return;
      }
      for (const penumbra::StreamInfo& stream : streams) {
        if (stream.type() != penumbra::StreamType::kText) {
          source_languages_[stream.track_id] = stream.language;
          continue;
        }
        TextTrackMetadata metadata = MetadataForContainerTextTrack(stream);
        auto track = std::make_shared<TextTrack>(
            metadata.kind, std::move(metadata.label),
            std::move(metadata.language), text_options_.CueMemoryBudgetBytes());
        inband_tracks_[stream.track_id] = std::move(track);
        AddSourceTextTrack(inband_tracks_.at(stream.track_id));
      }
    }

    void OnTextSample(penumbra::StreamInfo stream,
                      penumbra::EncodedSample sample) override {
      const auto found = inband_tracks_.find(stream.track_id);
      if (found == inband_tracks_.end()) {
        return;
      }
      TextTrackWarnings warnings;
      static_cast<void>(LoadTextTrackSample(*found->second, stream, sample, 0.0,
                                            &warnings, text_options_.parse));
      ReportTextWarnings(*found->second, warnings);
    }

    void OnMetadataStream(const demux::MetadataStreamInfo& stream) override {
      if (closed_) {
        return;
      }
      if (stream.kind != demux::MetadataKind::kCaptions) {
        if (text_options_.timed_metadata) {
          metadata_streams_[stream.stream_id] = stream;
        }
        return;
      }
      if (text_tracks_ == nullptr) {
        return;
      }
      caption_streams_[stream.stream_id] = stream.source_track_id;
      if (!caption_decoders_.contains(stream.source_track_id)) {
        caption_decoders_.emplace(stream.source_track_id,
                                  std::make_unique<text::CeaDecoder>());
      }
    }

    void OnTimedMetadata(demux::TimedMetadataItem item) override {
      if (closed_) {
        return;
      }
      const auto metadata_stream = metadata_streams_.find(item.stream_id);
      if (metadata_stream != metadata_streams_.end()) {
        ForwardTimedMetadata(metadata_stream->second, item);
        return;
      }
      const auto source_track = caption_streams_.find(item.stream_id);
      if (closed_ || source_track == caption_streams_.end() ||
          text_tracks_ == nullptr) {
        return;
      }
      const auto decoder = caption_decoders_.find(source_track->second);
      if (decoder == caption_decoders_.end()) {
        return;
      }
      const double time = TimestampSeconds(item.time);
      const uint64_t generation = caption_generation_;
      const std::vector<text::CaptionSnapshot> snapshots =
          decoder->second->Push(item.payload.span(), time);
      for (const text::CaptionSnapshot& snapshot : snapshots) {
        if (!ApplyCaptionSnapshot(source_track->second, snapshot, generation)) {
          return;
        }
      }
    }

    bool ApplyCaptionSnapshot(uint32_t source_track,
                              const text::CaptionSnapshot& snapshot,
                              uint64_t generation) {
      if (closed_ || generation != caption_generation_) {
        return false;
      }
      const uint64_t service_key =
          CaptionServiceKey(snapshot.digital, snapshot.service);
      const uint64_t source_id = manifest_type_.has_value() ? 0 : source_track;
      const uint64_t key = (source_id << 9) | service_key;
      auto track = caption_tracks_.find(key);
      if (track == caption_tracks_.end()) {
        const auto declared = caption_service_tracks_.find(service_key);
        if (declared == caption_service_tracks_.end()) {
          const auto language = source_languages_.find(source_track);
          const char* prefix = snapshot.digital ? "SERVICE" : "CC";
          auto created = std::make_shared<TextTrack>(
              TextTrackKind::kCaptions,
              prefix + std::to_string(snapshot.service),
              language == source_languages_.end() ? "" : language->second,
              text_options_.CueMemoryBudgetBytes());
          track = caption_tracks_.emplace(key, std::move(created)).first;
          AddSourceTextTrack(track->second);
        } else {
          track = caption_tracks_.emplace(key, declared->second).first;
        }
        if (!closed_ && text_options_.cea_selection != nullptr) {
          text_options_.cea_selection->AddCandidate(
              snapshot.digital, snapshot.service, track->second);
        }
        if (closed_ || generation != caption_generation_) {
          return false;
        }
      }
      caption_timelines_[key].Apply(*track->second, snapshot);
      return true;
    }

    void ForwardTimedMetadata(const demux::MetadataStreamInfo& stream,
                              const demux::TimedMetadataItem& item) const {
      if (!text_options_.timed_metadata || !item.time.is_known()) {
        return;
      }
      TimedMetadata metadata;
      metadata.kind = stream.kind == demux::MetadataKind::kId3
                          ? TimedMetadataKind::kId3
                          : TimedMetadataKind::kEmsg;
      metadata.scheme = stream.scheme;
      metadata.value = stream.value;
      metadata.id = item.event_id;
      metadata.start_time = TimestampSeconds(item.time);
      if (item.duration.is_known()) {
        metadata.duration = TimestampSeconds(item.duration);
      }
      const std::span<const uint8_t> payload = item.payload.span();
      metadata.payload.assign(payload.begin(), payload.end());
      text_options_.timed_metadata(std::move(metadata));
    }

    static double TimestampSeconds(const penumbra::Timestamp& timestamp) {
      const auto micros = penumbra::Rescale(
          timestamp.value, timestamp.time_base, penumbra::kMicrosecondTimeBase,
          penumbra::Rounding::kNearest);
      return micros.has_value() ? static_cast<double>(*micros) / 1000000.0
                                : 0.0;
    }

    static uint64_t CaptionServiceKey(bool digital, uint8_t service) {
      return (uint64_t{digital} << 8) | service;
    }

    static std::optional<uint8_t> CaptionService(std::string_view identifier,
                                                 std::string_view prefix) {
      if (!identifier.starts_with(prefix)) {
        return std::nullopt;
      }
      unsigned int service = 0;
      const std::string_view suffix = identifier.substr(prefix.size());
      if (suffix.empty()) {
        return std::nullopt;
      }
      for (const char digit : suffix) {
        if (digit < '0' || digit > '9') {
          return std::nullopt;
        }
        service = (service * 10) + static_cast<unsigned int>(digit - '0');
        if (service > 63) {
          return std::nullopt;
        }
      }
      if (service == 0) {
        return std::nullopt;
      }
      return static_cast<uint8_t>(service);
    }

    void DiscoverSiblings() {
      if (!text_options_.auto_discover_siblings || text_tracks_ == nullptr ||
          text_track_loader_ == nullptr || resolved_.byte_stream == nullptr ||
          !resolved_.url.scheme.has_value() ||
          *resolved_.url.scheme != "file") {
        return;
      }
      const std::string& path = resolved_.url.path;
      const size_t slash = path.find_last_of('/');
      const std::string filename =
          path.substr(slash == std::string::npos ? 0 : slash + 1);
      const size_t dot = filename.find_last_of('.');
      auto stem = std::make_shared<std::string>(filename.substr(0, dot));
      const std::string source_url = resolved_.url.ToString();
      const std::weak_ptr<Impl> weak = shared_from_this();
      resolved_.byte_stream->ListSiblingFileUrls(
          source_url, [weak, source_url, stem](auto siblings) {
            const auto self = weak.lock();
            if (self == nullptr || self->closed_ || !siblings.ok()) {
              return;
            }
            auto urls = std::make_shared<std::vector<std::string>>(
                std::move(*siblings));
            static_cast<void>(
                self->runner_->PostTask([weak, source_url, stem, urls] {
                  if (const auto owner = weak.lock();
                      owner != nullptr && !owner->closed_) {
                    owner->AddSiblingTracks(source_url, *stem, *urls);
                  }
                }));
          });
    }

    void AddSiblingTracks(const std::string& source_url,
                          const std::string& stem,
                          const std::vector<std::string>& siblings) {
      for (const std::string& sibling : siblings) {
        if (sibling == source_url) {
          continue;
        }
        const std::string filename = FilenameFromUrl(sibling);
        const std::optional<std::string> language =
            LanguageForSibling(filename, stem);
        if (!language.has_value()) {
          continue;
        }
        AddSiblingTrack(sibling, *language);
      }
    }

    static std::string FilenameFromUrl(std::string_view url) {
      const size_t slash = url.find_last_of('/');
      return std::string(
          url.substr(slash == std::string_view::npos ? 0 : slash + 1));
    }

    static std::optional<std::string> LanguageForSibling(
        const std::string& filename, const std::string& stem) {
      const size_t extension_dot = filename.find_last_of('.');
      if (extension_dot == std::string::npos) {
        return std::nullopt;
      }
      const std::string extension = filename.substr(extension_dot + 1);
      const std::string name = filename.substr(0, extension_dot);
      if (extension == "srt" && name == stem) {
        return std::string();
      }
      if (extension == "vtt" && name.starts_with(stem + ".")) {
        std::string language = name.substr(stem.size() + 1);
        if (!language.empty()) {
          return language;
        }
      }
      return std::nullopt;
    }

    void AddSourceTextTrack(const std::shared_ptr<TextTrack>& track) {
      if (closed_) {
        return;
      }
      source_text_tracks_.push_back(track);
      text_tracks_->Add(track);
    }

    void ReportTextWarnings(const TextTrack& track,
                            const TextTrackWarnings& warnings) {
      if (closed_ || sink_ == nullptr || !warnings.out_of_subset ||
          !warned_text_tracks_.insert(track.id()).second) {
        return;
      }
      sink_->OnSourceError(TextFeatureUnsupportedDetail(track));
    }

    void AddSiblingTrack(const std::string& sibling,
                         const std::string& language) {
      auto track = std::make_shared<TextTrack>(
          TextTrackKind::kSubtitles, language.empty() ? "Subtitles" : language,
          language, text_options_.CueMemoryBudgetBytes());
      AddSourceTextTrack(track);
      const std::weak_ptr<Impl> weak = shared_from_this();
      text_track_loader_(
          sibling, text_options_.max_payload_bytes,
          [weak, track, fallback = text_options_.fallback_encoding,
           auto_detect = text_options_.auto_detect_encoding,
           parse = text_options_.parse,
           converter = text_options_.charset_converter](auto payload) {
            if (const auto self = weak.lock();
                self != nullptr && !self->closed_ && payload.ok()) {
              TextTrackWarnings warnings;
              static_cast<void>(
                  LoadTextTrackPayload(*track, *payload, fallback, auto_detect,
                                       0.0, &warnings, parse, converter));
              self->ReportTextWarnings(*track, warnings);
            }
          });
    }

    void ReadManifest(source::SourceType type) {
      manifest_type_ = type;
      const size_t limit =
          type == source::SourceType::kDash
              ? max_mpd_bytes_ +
                    static_cast<size_t>(max_mpd_bytes_ <
                                        std::numeric_limits<size_t>::max())
              : kMaxManifestBytes;
      const size_t size = data_source_->Info().size.has_value()
                              ? static_cast<size_t>(std::min<uint64_t>(
                                    *data_source_->Info().size, limit))
                              : limit;
      const std::weak_ptr<Impl> weak = shared_from_this();
      read_request_ = reader_->Read(
          0, size, [weak](absl::StatusOr<penumbra::SharedBytes> result) {
            if (const auto self = weak.lock()) {
              self->read_request_.reset();
              self->OnManifest(std::move(result));
            }
          });
    }

    struct AudioCandidate {
      std::shared_ptr<const manifest::SwitchingSet> set;
      std::shared_ptr<const manifest::Track> track;
      bool is_default;
      bool autoselect;
    };

    void SelectInitialAudioTrack(const std::vector<AudioCandidate>& audio_sets,
                                 bool prefer_hls_default) {
      if (audio_sets.empty()) {
        return;
      }
      std::vector<std::string> languages;
      std::vector<std::uint8_t> descriptions;
      languages.reserve(audio_sets.size());
      descriptions.reserve(audio_sets.size());
      for (const auto& candidate : audio_sets) {
        languages.push_back(candidate.set->language);
        descriptions.push_back(
            std::ranges::find(candidate.set->roles,
                              manifest::Role::kDescription) !=
                    candidate.set->roles.end()
                ? 1
                : 0);
      }
      auto index = FindPreferredAudioTrack(preferred_languages_, languages,
                                           descriptions, prefer_descriptions_);
      if (!index.has_value()) {
        auto preferred = audio_sets.end();
        if (prefer_hls_default) {
          preferred = std::ranges::find_if(
              audio_sets,
              [](const auto& candidate) { return candidate.is_default; });
        }
        if (preferred == audio_sets.end()) {
          preferred =
              std::ranges::find_if(audio_sets, [](const auto& candidate) {
                return candidate.is_default || candidate.autoselect ||
                       std::ranges::find(candidate.set->roles,
                                         manifest::Role::kMain) !=
                           candidate.set->roles.end();
              });
        }
        index = preferred == audio_sets.end()
                    ? 0
                    : static_cast<std::size_t>(preferred - audio_sets.begin());
        if (prefer_descriptions_) {
          index = PreferDescriptionForLanguage(*index, languages, descriptions);
        }
      }
      initial_audio_track_ = audio_sets[*index].track->id;
    }

    static const manifest::Track* InitialVideoTrack(
        const manifest::Presentation& presentation) {
      for (const auto& period : presentation.periods) {
        for (const auto& set : period->switching_sets) {
          if (set->type == penumbra::StreamType::kVideo &&
              !set->tracks.empty()) {
            return set->tracks.front().get();
          }
        }
      }
      return nullptr;
    }

    static std::optional<std::string> ActiveAudioGroup(
        const manifest::Presentation& presentation,
        const manifest::Track* video) {
      if (presentation.protocol != manifest::Protocol::kHls ||
          video == nullptr) {
        return std::nullopt;
      }
      const auto* extension =
          std::get_if<manifest::HlsTrackExtension>(&video->extension);
      return extension == nullptr ? std::nullopt : extension->audio_group;
    }

    static bool HasSingleAudioGroup(
        const manifest::Presentation& presentation) {
      if (!presentation.hls.has_value()) {
        return false;
      }
      std::optional<std::string_view> first_group;
      for (const auto& rendition : presentation.hls->renditions) {
        if (rendition.type != manifest::RenditionType::kAudio) {
          continue;
        }
        if (!first_group.has_value()) {
          first_group = rendition.group_id;
        } else if (*first_group != rendition.group_id) {
          return false;
        }
      }
      return first_group.has_value();
    }

    absl::Status ConfigureInitialAudio(
        const manifest::Presentation& presentation) {
      const auto* video = InitialVideoTrack(presentation);
      const auto active_group = ActiveAudioGroup(presentation, video);
      auto candidates = AudioCandidates(presentation, video, active_group);
      if (!candidates.ok()) {
        return candidates.status();
      }
      if (active_group.has_value() && candidates->empty()) {
        return absl::InvalidArgumentError(
            "initial HLS video audio group has no usable rendition");
      }
      const auto muxed_default = std::ranges::find_if(
          *candidates, [](const AudioCandidate& candidate) {
            return candidate.is_default && candidate.track->IsMuxedAudio();
          });
      if (muxed_default != candidates->end()) {
        std::rotate(candidates->begin(), muxed_default,
                    std::next(muxed_default));
      }
      SelectInitialAudioTrack(
          *candidates,
          active_group.has_value() || HasSingleAudioGroup(presentation));
      return absl::OkStatus();
    }

    void OnManifest(absl::StatusOr<penumbra::SharedBytes> result) {
      if (closed_) {
        return;
      }
      if (!result.ok()) {
        FailOrRetryOpen(result.status());
        return;
      }
      const std::string_view text(reinterpret_cast<const char*>(result->data()),
                                  result->size());
      std::string manifest_url = resolved_.url.ToString();
      if (manifest_type_ == source::SourceType::kDash &&
          !data_source_->Info().final_url.empty()) {
        manifest_url = data_source_->Info().final_url;
        if (!injected_cmcd_.empty()) {
          auto logical = source::RemoveInjectedCmcdQuery(
              std::move(manifest_url), injected_cmcd_);
          if (!logical.ok()) {
            Fail(logical.status());
            return;
          }
          manifest_url = std::move(*logical);
        }
      }
      absl::StatusOr<manifest::Presentation> presentation =
          manifest_type_ == source::SourceType::kHls
              ? manifest::ParseHlsPlaylist(
                    text, {.base_uri = resolved_.url.ToString(),
                           .query_parameters = {},
                           .imported_variables = {},
                           .strict = false,
                           .warning_sink = {}})
              : manifest::ParseDashMpd(
                    text, manifest_url,
                    manifest::DashParseOptions{
                        .max_bytes = max_mpd_bytes_,
                        .low_latency =
                            !load_settings_.has_value() ||
                            load_settings_->Get(settings::kDashLlEnabled)});
      if (!presentation.ok()) {
        Fail(presentation.status());
        return;
      }
      if (const absl::Status status = ConfigureInitialAudio(*presentation);
          !status.ok()) {
        Fail(status);
        return;
      }
      pipeline::AdaptiveSourceConfig config;
      const std::string response_url = data_source_->Info().final_url;
      AddManifestTextTracks(
          *presentation, presentation->hls.has_value() && !response_url.empty()
                             ? response_url
                             : manifest_url);
      config.presentation =
          std::make_shared<manifest::Presentation>(std::move(*presentation));
      config.manifest_url = std::move(manifest_url);
      config.initial_audio_track = initial_audio_track_;
      config.transport = transport_;
      config.crypto = crypto_;
      config.runner = runner_;
      config.cmcd = cmcd_;
      config.cmcd_session_id = cmcd_session_id_;
      config.max_mpd_bytes = max_mpd_bytes_;
      UseLoadSettings(config);
      config.capabilities = capabilities_;
      config.bandwidth_estimator = bandwidth_estimator_;
      config.text_observer = shared_from_this();
      ObserveDashPresentation(config);
      if (!pending_hls_subtitles_.empty()) {
        config.on_hls_initial_playlist =
            [weak = weak_from_this()](
                bool live, pipeline::HlsRenditionReportRequest request) {
              if (const auto self = weak.lock(); self && !self->closed_) {
                self->hls_subtitles_ready_ = true;
                if (live) {
                  self->hls_subtitle_request_ = std::move(request);
                }
                self->LoadPendingHlsSubtitles();
              }
            };
      }
      auto created = pipeline::AdaptiveSource::Create(std::move(config));
      if (!created.ok()) {
        Fail(created.status());
        return;
      }
      adaptive_ = created->get();
      active_ = std::move(*created);
      active_->Open(sink_);
      StartImmediateHlsSubtitles();
    }

    static bool MatchesRendition(const manifest::HlsRendition& rendition,
                                 const manifest::SwitchingSet& set,
                                 const manifest::HlsTrackExtension& extension) {
      if (rendition.type != manifest::RenditionType::kAudio ||
          rendition.group_id != extension.audio_group ||
          rendition.name != set.label ||
          rendition.language.value_or("") != set.language ||
          rendition.uri.has_value() == extension.muxed_audio ||
          rendition.characteristics != extension.characteristics) {
        return false;
      }
      if (!rendition.channels.has_value()) {
        return extension.channels.empty();
      }
      return extension.channels.size() == 1 &&
             extension.channels.front() == *rendition.channels;
    }

    static absl::StatusOr<std::optional<AudioCandidate>> HlsAudioCandidate(
        const manifest::HlsPresentationExtension& hls,
        const std::shared_ptr<const manifest::SwitchingSet>& set,
        const std::optional<std::string>& group) {
      const auto track =
          std::ranges::find_if(set->tracks, [&](const auto& candidate) {
            const auto* extension =
                std::get_if<manifest::HlsTrackExtension>(&candidate->extension);
            return extension != nullptr &&
                   (group.has_value() ? extension->audio_group == group
                                      : !extension->muxed_audio);
          });
      if (track == set->tracks.end()) {
        return std::nullopt;
      }
      const auto& extension =
          std::get<manifest::HlsTrackExtension>((*track)->extension);
      if (extension.muxed_audio && extension.audio_group &&
          (*track)->id ==
              manifest::HlsEmbeddedAudioTrackId(*extension.audio_group)) {
        return AudioCandidate{.set = set,
                              .track = *track,
                              .is_default = set->is_default,
                              .autoselect = set->autoselect};
      }
      const auto matches = [&](const auto& rendition) {
        return MatchesRendition(rendition, *set, extension);
      };
      const auto rendition = std::ranges::find_if(hls.renditions, matches);
      if (rendition == hls.renditions.end()) {
        return std::nullopt;
      }
      const bool ambiguous =
          std::ranges::any_of(hls.renditions, [&](const auto& value) {
            return &value != &*rendition && matches(value) &&
                   (value.is_default != rendition->is_default ||
                    value.autoselect != rendition->autoselect);
          });
      if (ambiguous) {
        return absl::InvalidArgumentError(
            "ambiguous HLS audio rendition metadata");
      }
      if (!(*track)->IsMuxedAudio() &&
          !(*track)->segments.Location().has_value() &&
          !(*track)->segments.is_resolved()) {
        return std::nullopt;
      }
      return AudioCandidate{.set = set,
                            .track = *track,
                            .is_default = rendition->is_default,
                            .autoselect = rendition->autoselect};
    }

    static absl::StatusOr<std::optional<AudioCandidate>> AudioCandidateForSet(
        const manifest::Presentation& presentation,
        const std::shared_ptr<const manifest::SwitchingSet>& set,
        const manifest::Track* video,
        const std::optional<std::string>& active_group) {
      if (set->type != penumbra::StreamType::kAudio || set->tracks.empty()) {
        return std::nullopt;
      }
      if (!presentation.hls.has_value()) {
        return AudioCandidate{.set = set,
                              .track = set->tracks.front(),
                              .is_default = set->is_default,
                              .autoselect = set->autoselect};
      }
      if (active_group.has_value() &&
          std::ranges::find(video->allowed_audio, set->id) ==
              video->allowed_audio.end()) {
        return std::nullopt;
      }
      return HlsAudioCandidate(*presentation.hls, set, active_group);
    }

    static absl::StatusOr<std::vector<AudioCandidate>> AudioCandidates(
        const manifest::Presentation& presentation,
        const manifest::Track* video,
        const std::optional<std::string>& active_group) {
      std::vector<AudioCandidate> sets;
      if (active_group.has_value() && !presentation.hls.has_value()) {
        return sets;
      }
      for (const auto& period : presentation.periods) {
        for (const auto& set : period->switching_sets) {
          auto candidate =
              AudioCandidateForSet(presentation, set, video, active_group);
          if (!candidate.ok()) {
            return candidate.status();
          }
          if (candidate->has_value()) {
            sets.push_back(std::move(**candidate));
          }
        }
        if (!sets.empty()) {
          break;
        }
      }
      return sets;
    }

    void AddManifestTextTracks(const manifest::Presentation& presentation,
                               std::string_view manifest_url) {
      if (text_tracks_ == nullptr) {
        return;
      }
      if (presentation.hls.has_value()) {
        AddHlsTextTracks(*presentation.hls, manifest_url);
        return;
      }
      SyncDashText(
          presentation, manifest_url,
          {.add_caption_tracks = true,
           .load = presentation.type == manifest::PresentationType::kStatic});
    }

    struct DashTextSync {
      bool add_caption_tracks = false;
      bool load = false;
    };

    struct DashTextKey {
      TextTrackKind kind = TextTrackKind::kSubtitles;
      std::string label;
      std::string language;
      bool forced = false;
      std::size_t ordinal = 0;

      bool operator==(const DashTextKey&) const = default;
    };

    using DashTextSources = std::vector<std::vector<DashTextSource>>;

    struct DashTextRendition {
      DashTextKey key;
      std::shared_ptr<TextTrack> track;
      std::shared_ptr<DashTextLoader> loader;
    };

    void SyncDashText(const manifest::Presentation& presentation,
                      std::string_view manifest_url, DashTextSync sync) {
      DashTextSources sources(dash_text_.size());
      for (const auto& period : presentation.periods) {
        CollectDashText(*period, sync.add_caption_tracks, sources);
      }
      if (!sync.load) {
        return;
      }
      const bool live =
          presentation.type == manifest::PresentationType::kDynamic;
      for (std::size_t position = 0;
           position < sources.size() && position < dash_text_.size();
           ++position) {
        if (const auto loader = dash_text_.at(position).loader) {
          loader->Update(sources.at(position), manifest_url, live);
        }
      }
    }

    void CollectDashText(const manifest::Period& period,
                         bool add_caption_tracks, DashTextSources& sources) {
      std::vector<DashTextKey> seen;
      for (const auto& switching_set : period.switching_sets) {
        if (closed_) {
          return;
        }
        if (switching_set->type != penumbra::StreamType::kText) {
          if (add_caption_tracks) {
            AddDashCaptionTracks(*switching_set);
          }
          continue;
        }
        const std::size_t position = DashTextRenditionFor(*switching_set, seen);
        if (closed_) {
          return;
        }
        RegisterDashCaptionServices(*switching_set,
                                    dash_text_.at(position).track);
        sources.resize(dash_text_.size());
        if (!switching_set->tracks.empty()) {
          sources.at(position).push_back(
              {.track = switching_set->tracks.front(),
               .period_end = period.End()});
        }
      }
    }

    void AddDashCaptionTracks(const manifest::SwitchingSet& switching_set) {
      for (const manifest::DashDescriptor& descriptor :
           switching_set.accessibility) {
        AddDashCaptionTrack(descriptor, switching_set);
      }
    }

    std::size_t DashTextRenditionFor(
        const manifest::SwitchingSet& switching_set,
        std::vector<DashTextKey>& seen) {
      const TextTrackMetadata metadata =
          MetadataForManifestTextTrack(switching_set);
      DashTextKey key{.kind = metadata.kind,
                      .label = metadata.label,
                      .language = metadata.language,
                      .forced = switching_set.forced,
                      .ordinal = 0};
      key.ordinal = static_cast<std::size_t>(
          std::ranges::count_if(seen, [&key](const DashTextKey& other) {
            return other.kind == key.kind && other.label == key.label &&
                   other.language == key.language && other.forced == key.forced;
          }));
      seen.push_back(key);
      const auto found =
          std::ranges::find(dash_text_, key, &DashTextRendition::key);
      if (found != dash_text_.end()) {
        return static_cast<std::size_t>(
            std::distance(dash_text_.begin(), found));
      }
      auto track = std::make_shared<TextTrack>(
          metadata.kind, metadata.label, metadata.language,
          text_options_.CueMemoryBudgetBytes());
      const std::size_t position = dash_text_.size();
      dash_text_.push_back({.key = std::move(key),
                            .track = track,
                            .loader = text_track_loader_ == nullptr
                                          ? nullptr
                                          : CreateDashLoader(track)});
      AddSourceTextTrack(track);
      if (!closed_ && text_options_.cea_selection != nullptr) {
        text_options_.cea_selection->AddManifestCandidate(
            track, switching_set.is_default, switching_set.forced);
      }
      return position;
    }

    std::shared_ptr<DashTextLoader> CreateDashLoader(
        const std::shared_ptr<TextTrack>& track) {
      const std::weak_ptr<Impl> weak = shared_from_this();
      return std::make_shared<DashTextLoader>(DashTextLoaderConfig{
          .track = track,
          .runner = runner_,
          .load = text_track_loader_,
          .max_payload_bytes = text_options_.max_payload_bytes,
          .parse = text_options_.parse,
          .deliver = [weak, track](const std::string& payload,
                                   TextSegmentTiming timing) {
            if (const auto self = weak.lock(); self && !self->closed_) {
              self->DeliverTextSegment(*track, payload, timing);
            }
          }});
    }

    void UseLoadSettings(pipeline::AdaptiveSourceConfig& config) const {
      config.settings = load_settings_;
      if (load_settings_.has_value()) {
        config.dash_start_delay_ms =
            load_settings_->Get(settings::kDashLiveStartDelayMs);
        config.dash_default_utc_timing_url =
            load_settings_->Get(settings::kDashLiveDefaultUtcTimingUrl);
      }
    }

    void ObserveDashPresentation(pipeline::AdaptiveSourceConfig& config) {
      if (text_tracks_ == nullptr ||
          config.presentation->protocol != manifest::Protocol::kDash ||
          config.presentation->type != manifest::PresentationType::kDynamic) {
        return;
      }
      config.on_dash_presentation =
          [weak = weak_from_this()](
              std::shared_ptr<const manifest::Presentation> updated,
              std::string url) {
            if (const auto self = weak.lock(); self && !self->closed_) {
              self->PostDashTextUpdate(std::move(updated), std::move(url));
            }
          };
    }

    void PostDashTextUpdate(
        std::shared_ptr<const manifest::Presentation> presentation,
        std::string manifest_url) {
      const std::weak_ptr<Impl> weak = weak_from_this();
      runner_->PostTask([weak, presentation = std::move(presentation),
                         manifest_url = std::move(manifest_url)] {
        const auto self = weak.lock();
        if (self == nullptr || self->closed_) {
          return;
        }
        self->SyncDashText(*presentation, manifest_url,
                           {.add_caption_tracks = false, .load = true});
      });
    }

    void AddHlsTextTracks(
        const manifest::HlsPresentationExtension& hls_presentation,
        std::string_view manifest_url) {
      for (const manifest::HlsRendition& rendition :
           hls_presentation.renditions) {
        if (rendition.type == manifest::RenditionType::kSubtitles ||
            rendition.type == manifest::RenditionType::kClosedCaptions) {
          AddHlsTextTrack(rendition, manifest_url);
        }
      }
    }

    void AddHlsTextTrack(const manifest::HlsRendition& rendition,
                         std::string_view manifest_url) {
      const TextTrackMetadata metadata = MetadataForHlsTextRendition(rendition);
      auto track = std::make_shared<TextTrack>(
          metadata.kind, metadata.label, metadata.language,
          text_options_.CueMemoryBudgetBytes());
      AddSourceTextTrack(track);
      if (closed_) {
        return;
      }
      if (rendition.type == manifest::RenditionType::kSubtitles &&
          text_options_.cea_selection != nullptr) {
        text_options_.cea_selection->AddManifestCandidate(
            track, rendition.is_default, rendition.forced);
      }
      RegisterHlsCaptionService(rendition, track);
      if (text_track_loader_ != nullptr &&
          rendition.type == manifest::RenditionType::kSubtitles &&
          rendition.uri.has_value() && !rendition.uri->empty()) {
        const auto url = source::ResolveReference(manifest_url, *rendition.uri);
        if (url.ok()) {
          const bool use_reports =
              !load_settings_.has_value() ||
              (load_settings_->Get(settings::kHlsLlEnabled) &&
               load_settings_->Get(settings::kHlsLlBlockingReload) &&
               load_settings_->Get(settings::kHlsLlUseRenditionReports));
          if (use_reports) {
            pending_hls_subtitles_.push_back(
                {.uri = url->ToString(), .track = track});
            TextTrackModeObserver::Set(
                *track, [weak = weak_from_this(), runner = runner_] {
                  runner->PostTask([weak] {
                    if (const auto self = weak.lock()) {
                      self->LoadPendingHlsSubtitles();
                    }
                  });
                });
          } else {
            immediate_hls_subtitles_.push_back(
                {.uri = url->ToString(), .track = track});
          }
        }
      }
    }

    void LoadPendingHlsSubtitles() {
      if (closed_ || !hls_subtitles_ready_) {
        return;
      }
      const auto selected_range = std::ranges::stable_partition(
          pending_hls_subtitles_, [this](const HlsSubtitle& entry) {
            return hls_subtitle_request_ &&
                   entry.track->mode() == TextTrackMode::kDisabled;
          });
      const std::vector<HlsSubtitle> selected(
          std::make_move_iterator(selected_range.begin()),
          std::make_move_iterator(selected_range.end()));
      pending_hls_subtitles_.erase(selected_range.begin(),
                                   selected_range.end());
      for (const auto& entry : selected) {
        TextTrackModeObserver::Set(*entry.track, {});
      }
      for (const auto& entry : selected) {
        if (closed_) {
          return;
        }
        StartHlsText(entry.uri, entry.track,
                     hls_subtitle_request_ ? hls_subtitle_request_(entry.uri)
                                           : std::nullopt);
      }
    }

    void RegisterHlsCaptionService(const manifest::HlsRendition& rendition,
                                   const std::shared_ptr<TextTrack>& track) {
      if (rendition.type != manifest::RenditionType::kClosedCaptions ||
          !rendition.in_stream_id.has_value()) {
        return;
      }
      if (const auto service = CaptionService(*rendition.in_stream_id, "CC")) {
        caption_service_tracks_[CaptionServiceKey(false, *service)] = track;
      } else if (const auto service =
                     CaptionService(*rendition.in_stream_id, "SERVICE")) {
        caption_service_tracks_[CaptionServiceKey(true, *service)] = track;
      }
    }

    void AddDashCaptionTrack(const manifest::DashDescriptor& descriptor,
                             const manifest::SwitchingSet& switching_set) {
      const bool cea608 =
          descriptor.scheme_id_uri == "urn:scte:dash:cc:cea-608:2015";
      const bool cea708 =
          descriptor.scheme_id_uri == "urn:scte:dash:cc:cea-708:2015";
      if (!cea608 && !cea708) {
        return;
      }
      const std::string_view prefix = cea608 ? "CC" : "SERVICE";
      const auto service = CaptionService(descriptor.value, prefix);
      if (!service.has_value()) {
        return;
      }
      auto track = std::make_shared<TextTrack>(
          TextTrackKind::kCaptions, descriptor.value, switching_set.language,
          text_options_.CueMemoryBudgetBytes());
      AddSourceTextTrack(track);
      caption_service_tracks_[CaptionServiceKey(cea708, *service)] = track;
    }

    void RegisterDashCaptionServices(
        const manifest::SwitchingSet& switching_set,
        const std::shared_ptr<TextTrack>& track) {
      for (const manifest::DashDescriptor& descriptor :
           switching_set.accessibility) {
        RegisterDashCaptionService(descriptor, track);
      }
    }

    void RegisterDashCaptionService(const manifest::DashDescriptor& descriptor,
                                    const std::shared_ptr<TextTrack>& track) {
      if (descriptor.scheme_id_uri == "urn:scte:dash:cc:cea-608:2015") {
        if (const auto service = CaptionService(descriptor.value, "CC")) {
          caption_service_tracks_[CaptionServiceKey(false, *service)] = track;
        }
      } else if (descriptor.scheme_id_uri == "urn:scte:dash:cc:cea-708:2015") {
        if (const auto service = CaptionService(descriptor.value, "SERVICE")) {
          caption_service_tracks_[CaptionServiceKey(true, *service)] = track;
        }
      }
    }

    void StartImmediateHlsSubtitles() {
      for (const auto& entry : std::exchange(immediate_hls_subtitles_, {})) {
        if (closed_) {
          return;
        }
        StartHlsText(entry.uri, entry.track, std::nullopt);
      }
    }

    void StartHlsText(const std::string& playlist_url,
                      const std::shared_ptr<TextTrack>& track,
                      const std::optional<std::string>& directed_url) {
      const std::weak_ptr<Impl> weak = shared_from_this();
      auto refresher =
          std::make_shared<HlsTextRefresher>(HlsTextRefresherConfig{
              .playlist_url = playlist_url,
              .track = track,
              .runner = runner_,
              .load = text_track_loader_,
              .max_payload_bytes = text_options_.max_payload_bytes,
              .place =
                  [weak](const manifest::Segment& segment) {
                    const auto self = weak.lock();
                    return self == nullptr || self->adaptive_ == nullptr
                               ? pipeline::HlsTextPlacement{}
                               : self->adaptive_->PlaceHlsTextSegment(segment);
                  },
              .live =
                  [weak] {
                    const auto self = weak.lock();
                    return self != nullptr && self->adaptive_ != nullptr &&
                           self->adaptive_->IsHlsLive();
                  },
              .deliver =
                  [weak, track](const std::string& payload,
                                TextSegmentTiming timing) {
                    if (const auto self = weak.lock(); self && !self->closed_) {
                      self->DeliverTextSegment(*track, payload, timing);
                    }
                  }});
      hls_text_refreshers_.push_back(refresher);
      refresher->Start(directed_url);
    }

    void DeliverTextSegment(TextTrack& track, std::string_view payload,
                            TextSegmentTiming timing) {
      TextTrackWarnings warnings;
      static_cast<void>(LoadTextSegmentPayload(
          track, payload, text_options_.fallback_encoding,
          text_options_.auto_detect_encoding, timing, &warnings,
          text_options_.parse, text_options_.charset_converter));
      ReportTextWarnings(track, warnings);
    }

    void RequestSamples(penumbra::SeekTicket ticket, uint32_t track_id,
                        size_t max_samples) const {
      if (active_ != nullptr) {
        active_->RequestSamples(ticket, track_id, max_samples);
      }
    }

    bool SelectAudioTrack(std::string_view id) const {
      return active_ != nullptr && active_->SelectAudioTrack(id);
    }

    bool SelectVideoTrack(std::string_view id) const {
      return active_ != nullptr && active_->SelectVideoTrack(id);
    }

    bool ClearVideoTrackSelection() const {
      return active_ != nullptr && active_->ClearVideoTrackSelection();
    }

    size_t QueuedVideoContinuation() const {
      return active_ == nullptr ? 0 : active_->QueuedVideoContinuation();
    }

    bool CanRefetch() const {
      return active_ == nullptr || active_->CanRefetch();
    }

    bool RestartTrack(penumbra::SeekTicket ticket, uint32_t track_id,
                      const pipeline::TrackRestart& window) const {
      return active_ != nullptr &&
             active_->RestartTrack(ticket, track_id, window);
    }

    pipeline::VideoReplacement VideoReplacementBelow(int32_t height) const {
      return active_ == nullptr ? pipeline::VideoReplacement::kUnavailable
                                : active_->VideoReplacementBelow(height);
    }

    std::string SelectedAudioTrackId() const {
      return active_ == nullptr ? std::string{}
                                : active_->SelectedAudioTrackId();
    }

    std::string SelectedVideoTrackId() const {
      return active_ == nullptr ? std::string{}
                                : active_->SelectedVideoTrackId();
    }

    std::optional<penumbra::TransportStatistics> GetTransportStatistics()
        const {
      return data_source_ == nullptr ? std::nullopt
                                     : data_source_->GetTransportStatistics();
    }

    std::optional<absl::Time> DateAt(penumbra::MediaTime position) const {
      return active_ == nullptr ? std::nullopt : active_->DateAt(position);
    }

    std::optional<absl::Time> TimelineStartDate() const {
      return active_ == nullptr ? std::nullopt : active_->TimelineStartDate();
    }

    pipeline::SeekPoint ResolveSeek(penumbra::MediaTime position,
                                    pipeline::SeekMode mode,
                                    pipeline::FastSeekSnap snap) const {
      if (active_ != nullptr) {
        return active_->ResolveSeek(position, mode, snap);
      }
      return {.presentation_time = position, .decode_time = position};
    }

    bool ScansForAccessPoints() const {
      return !closed_ && active_ != nullptr && active_->ScansForAccessPoints();
    }

    bool ResolveSeekByScanning(
        penumbra::MediaTime position, pipeline::FastSeekSnap snap,
        std::function<void(pipeline::SeekPoint)> resolved) const {
      return !closed_ && active_ != nullptr &&
             active_->ResolveSeekByScanning(position, snap,
                                            std::move(resolved));
    }

    void Seek(penumbra::SeekTicket ticket,
              penumbra::MediaTime decode_position) {
      if (closed_) {
        return;
      }
      const auto keep_alive = shared_from_this();
      const uint64_t generation = ResetCaptions();
      if (closed_ || generation != caption_generation_) {
        return;
      }
      if (active_ != nullptr) {
        active_->Seek(ticket, decode_position);
      }
    }

    uint64_t ResetCaptions() {
      const uint64_t generation = ++caption_generation_;
      auto timelines = std::exchange(caption_timelines_, {});
      for (auto& [track_id, decoder] : caption_decoders_) {
        static_cast<void>(track_id);
        decoder->Reset();
      }
      for (auto& [key, timeline] : timelines) {
        timeline.Reset(*caption_tracks_.at(key));
      }
      return generation;
    }

    void Fail(const absl::Status& status) {
      if (!closed_ && sink_ != nullptr) {
        sink_->OnOpenFailed(ErrorFor(status));
      }
      Close();
    }

    void Close() {
      if (closed_) {
        return;
      }
      const auto keep_alive = shared_from_this();
      closed_ = true;
      static_cast<void>(ResetCaptions());
      if (const auto selection = text_options_.cea_selection) {
        selection->Clear();
      }
      for (const auto& pending : pending_hls_subtitles_) {
        TextTrackModeObserver::Set(*pending.track, {});
      }
      pending_hls_subtitles_.clear();
      immediate_hls_subtitles_.clear();
      for (const auto& refresher : hls_text_refreshers_) {
        refresher->Stop();
      }
      hls_text_refreshers_.clear();
      for (const DashTextRendition& rendition : dash_text_) {
        if (rendition.loader != nullptr) {
          rendition.loader->Stop();
        }
      }
      dash_text_.clear();
      adaptive_ = nullptr;
      for (const auto& track : source_text_tracks_) {
        text_tracks_->Remove(track->id());
      }
      if (open_request_ != nullptr) {
        open_request_->Cancel();
        open_request_.reset();
      }
      if (detector_ != nullptr) {
        detector_->Cancel();
        detector_.reset();
      }
      if (read_request_ != nullptr) {
        read_request_->Cancel();
        read_request_.reset();
      }
      if (active_ != nullptr) {
        active_->Close();
        active_.reset();
      }
      if (reader_ != nullptr) {
        reader_->Close();
        reader_.reset();
      }
      if (data_source_ != nullptr) {
        data_source_->Close();
        data_source_.reset();
      }
      sink_.reset();
    }

    source::ResolvedSource resolved_;
    TextTrackList* text_tracks_;
    TextTrackRoutingOptions text_options_;
    TextTrackUrlLoader text_track_loader_;
    std::shared_ptr<base::SequencedTaskRunner> runner_;
    std::shared_ptr<penumbra::HttpTransport> transport_;
    std::shared_ptr<const base::UrlRedactor> redactor_;
    std::vector<std::string> preferred_languages_;
    bool prefer_descriptions_;
    pipeline::CmcdOptions cmcd_;
    std::string cmcd_session_id_;
    std::string injected_cmcd_;
    std::size_t max_mpd_bytes_;
    std::optional<settings::Snapshot> load_settings_;
    std::optional<fetch::BackoffPolicy> backoff_;
    std::unique_ptr<fetch::JitterSource> jitter_;
    int open_retries_ = 0;
    std::shared_ptr<const penumbra::CapabilityProvider> capabilities_;
    std::shared_ptr<abr::BandwidthEstimator> bandwidth_estimator_;
    std::shared_ptr<penumbra::CryptoProvider> crypto_;
    std::optional<manifest::TrackId> initial_audio_track_;
    std::shared_ptr<pipeline::SampleSink> sink_;
    std::shared_ptr<source::OpenRequest> open_request_;
    std::shared_ptr<source::ReadRequest> read_request_;
    std::shared_ptr<source::DataSource> data_source_;
    std::shared_ptr<source::BufferedReader> reader_;
    std::unique_ptr<source::SourceTypeDetector> detector_;
    std::unique_ptr<pipeline::SampleSource> active_;
    std::shared_ptr<pipeline::FallbackSlot> fallback_;
    demux::FallbackPolicy fallback_policy_;
    std::optional<std::pair<absl::Status, base::ErrorDetail>> own_rejection_;
    bool slot_rejected_ = false;
    bool siblings_discovered_ = false;
    struct HlsSubtitle {
      std::string uri;
      std::shared_ptr<TextTrack> track;
    };
    std::vector<HlsSubtitle> pending_hls_subtitles_;
    std::vector<HlsSubtitle> immediate_hls_subtitles_;
    std::vector<std::shared_ptr<HlsTextRefresher>> hls_text_refreshers_;
    std::vector<DashTextRendition> dash_text_;
    pipeline::AdaptiveSource* adaptive_ = nullptr;
    pipeline::HlsRenditionReportRequest hls_subtitle_request_;
    bool hls_subtitles_ready_ = false;
    std::map<uint32_t, std::shared_ptr<TextTrack>> inband_tracks_;
    std::set<std::string> warned_text_tracks_;
    std::map<uint32_t, std::string> source_languages_;
    std::map<uint32_t, uint32_t> caption_streams_;
    std::map<uint32_t, demux::MetadataStreamInfo> metadata_streams_;
    std::map<uint32_t, std::unique_ptr<text::CeaDecoder>> caption_decoders_;
    std::vector<std::shared_ptr<TextTrack>> source_text_tracks_;
    std::map<uint64_t, std::shared_ptr<TextTrack>> caption_tracks_;
    std::map<uint64_t, CaptionCueTimeline> caption_timelines_;
    uint64_t caption_generation_ = 0;
    std::map<uint64_t, std::shared_ptr<TextTrack>> caption_service_tracks_;
    std::optional<source::SourceType> manifest_type_;
    bool closed_ = false;
  };

  std::shared_ptr<Impl> impl_;
};

class TextPayloadRequest final
    : public std::enable_shared_from_this<TextPayloadRequest> {
 public:
  TextPayloadRequest(source::ResolvedSource resolved,
                     std::shared_ptr<base::SequencedTaskRunner> runner,
                     std::shared_ptr<const base::UrlRedactor> redactor,
                     size_t max_bytes, TextPayloadCallback callback)
      : resolved_(std::move(resolved)),
        runner_(std::move(runner)),
        redactor_(std::move(redactor)),
        max_bytes_(max_bytes),
        callback_(std::move(callback)) {}

  void Start() {
    if (resolved_.kind != source::ProviderKind::kByteStream ||
        resolved_.byte_stream == nullptr) {
      Finish(absl::UnimplementedError("text source is not a byte stream"));
      return;
    }
    penumbra::ByteStreamRequest request;
    request.url = resolved_.url.ToString();
    if (resolved_.credential.has_value()) {
      request.credential = resolved_.credential->credential;
    }
    const std::shared_ptr<TextPayloadRequest> self = shared_from_this();
    open_request_ = source::ByteStreamDataSource::Open(
        resolved_.byte_stream, std::move(request), runner_, redactor_, {},
        [self](absl::StatusOr<std::shared_ptr<source::DataSource>> result) {
          self->OnOpened(std::move(result));
        });
  }

 private:
  void OnOpened(absl::StatusOr<std::shared_ptr<source::DataSource>> result) {
    open_request_.reset();
    if (!result.ok()) {
      Finish(result.status());
      return;
    }
    data_source_ = std::move(*result);
    if (data_source_->Info().size.has_value() &&
        *data_source_->Info().size > max_bytes_) {
      Finish(
          absl::ResourceExhaustedError("text payload exceeds its byte limit"));
      return;
    }
    const std::shared_ptr<TextPayloadRequest> self = shared_from_this();
    read_request_ = data_source_->Read(
        0, max_bytes_ + 1, [self](absl::StatusOr<penumbra::SharedBytes> bytes) {
          self->OnRead(std::move(bytes));
        });
  }

  void OnRead(absl::StatusOr<penumbra::SharedBytes> bytes) {
    read_request_.reset();
    if (!bytes.ok()) {
      Finish(bytes.status());
      return;
    }
    if (bytes->size() > max_bytes_) {
      Finish(
          absl::ResourceExhaustedError("text payload exceeds its byte limit"));
      return;
    }
    Finish(std::string(reinterpret_cast<const char*>(bytes->data()),
                       bytes->size()));
  }

  void Finish(absl::StatusOr<std::string> result) {
    if (finished_) {
      return;
    }
    finished_ = true;
    if (open_request_ != nullptr) {
      open_request_->Cancel();
      open_request_.reset();
    }
    if (read_request_ != nullptr) {
      read_request_->Cancel();
      read_request_.reset();
    }
    if (data_source_ != nullptr) {
      data_source_->Close();
      data_source_.reset();
    }
    if (callback_) {
      callback_(std::move(result));
      callback_ = {};
    }
  }

  source::ResolvedSource resolved_;
  std::shared_ptr<base::SequencedTaskRunner> runner_;
  std::shared_ptr<const base::UrlRedactor> redactor_;
  size_t max_bytes_;
  TextPayloadCallback callback_;
  std::shared_ptr<source::OpenRequest> open_request_;
  std::shared_ptr<source::ReadRequest> read_request_;
  std::shared_ptr<source::DataSource> data_source_;
  bool finished_ = false;
};

}

SourceResolverCallback CreateSourceResolver(
    std::shared_ptr<const source::SourceResolver> resolver,
    std::shared_ptr<base::SequencedTaskRunner> runner,
    std::shared_ptr<penumbra::HttpTransport> transport,
    std::shared_ptr<const base::UrlRedactor> redactor,
    TextTrackUrlLoader text_track_loader,
    std::shared_ptr<const penumbra::CapabilityProvider> capabilities,
    std::shared_ptr<abr::BandwidthEstimator> bandwidth_estimator,
    std::shared_ptr<penumbra::CryptoProvider> crypto,
    std::shared_ptr<pipeline::FallbackSlot> fallback) {
  if (bandwidth_estimator == nullptr) {
    bandwidth_estimator = abr::CreateBandwidthEstimator();
  }
  return [resolver = std::move(resolver), runner = std::move(runner),
          transport = std::move(transport), redactor = std::move(redactor),
          text_track_loader = std::move(text_track_loader),
          capabilities = std::move(capabilities),
          bandwidth_estimator = std::move(bandwidth_estimator),
          crypto = std::move(crypto), fallback = std::move(fallback)](
             std::string_view url, TextTrackList* text_tracks,
             TextTrackRoutingOptions text_options,
             const std::vector<std::string>& preferred_languages,
             bool prefer_descriptions, const pipeline::CmcdOptions& cmcd,
             std::size_t max_mpd_bytes,
             const std::optional<settings::Snapshot>& load_settings)
             -> std::unique_ptr<pipeline::SampleSource> {
    auto result = resolver->Resolve(url);
    if (!result.ok()) {
      return std::make_unique<RejectedSource>(ErrorFor(result.status()));
    }
    return std::make_unique<RoutedSource>(
        std::move(*result), text_tracks, std::move(text_options),
        text_track_loader, runner, transport, redactor, preferred_languages,
        prefer_descriptions, cmcd, max_mpd_bytes, load_settings, capabilities,
        bandwidth_estimator, crypto, fallback);
  };
}

TextTrackUrlLoader CreateTextTrackUrlLoader(
    std::shared_ptr<const source::SourceResolver> resolver,
    std::shared_ptr<base::SequencedTaskRunner> runner,
    std::shared_ptr<const base::UrlRedactor> redactor) {
  return [resolver = std::move(resolver), runner = std::move(runner),
          redactor = std::move(redactor)](const std::string& url,
                                          size_t max_bytes,
                                          TextPayloadCallback callback) {
    source::ResolveOptions options;
    options.text_resource = true;
    auto resolved = resolver->Resolve(url, options);
    if (!resolved.ok()) {
      callback(resolved.status());
      return;
    }
    auto request = std::make_shared<TextPayloadRequest>(
        std::move(*resolved), runner, redactor, max_bytes, std::move(callback));
    request->Start();
  };
}

}
