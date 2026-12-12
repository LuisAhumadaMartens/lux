#ifndef UMBRA_PIPELINE_ADAPTIVE_SOURCE_H_
#define UMBRA_PIPELINE_ADAPTIVE_SOURCE_H_

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "penumbra/interface/evidence.h"
#include "penumbra/interface/http_transport.h"
#include "penumbra/interface/player.h"
#include "umbra/abr/bandwidth_estimator.h"
#include "umbra/abr/policy.h"
#include "umbra/base/task_runner.h"
#include "umbra/base/tick_clock.h"
#include "umbra/fetch/fetch_types.h"
#include "umbra/fetch/recovery_ladder.h"
#include "umbra/manifest/dash_mpd_parser.h"
#include "umbra/manifest/presentation.h"
#include "umbra/pipeline/buffer_manager.h"
#include "umbra/pipeline/cmcd_options.h"
#include "umbra/pipeline/progressive_source.h"
#include "umbra/pipeline/sample_source.h"
#include "umbra/settings/store.h"

namespace umbra::pipeline {

struct AdaptiveSourceConfig {
  std::shared_ptr<const manifest::Presentation> presentation;
  std::string manifest_url;
  std::optional<manifest::TrackId> initial_audio_track;
  std::shared_ptr<penumbra::HttpTransport> transport;
  std::shared_ptr<base::SequencedTaskRunner> runner;
  std::shared_ptr<fetch::IndexResolver> index_resolver;
  std::shared_ptr<fetch::TransferTimingSink> transfer_timing;
  std::shared_ptr<fetch::LoadPolicy> load_policy;
  std::shared_ptr<const abr::AbrPolicy> abr_policy;
  std::shared_ptr<abr::BandwidthEstimator> bandwidth_estimator;
  BufferManager::Config buffer;
  fetch::FetchConfig fetch;
  fetch::RecoveryConfig recovery;
  std::optional<settings::Snapshot> settings;
  std::shared_ptr<const penumbra::CapabilityProvider> capabilities;
  std::optional<CmcdOptions> cmcd;
  std::string cmcd_session_id;
  bool cmsd_enabled = false;
  std::size_t max_mpd_bytes = manifest::kDefaultDashMpdMaxBytes;
  const base::TickClock* clock = nullptr;
  std::shared_ptr<fetch::JitterSource> jitter;
  penumbra::MediaTime initial_position = penumbra::MediaTime::Zero();
  std::string dash_default_utc_timing_url;
  std::int64_t dash_start_delay_ms = -1;
  std::function<absl::Time()> wall_clock;
  std::shared_ptr<ProgressiveTextObserver> text_observer;
  std::shared_ptr<penumbra::EvidenceRecorder> evidence;
};

class AdaptiveSource final : public SampleSource {
 public:
  static absl::StatusOr<std::unique_ptr<AdaptiveSource>> Create(
      AdaptiveSourceConfig config);

  ~AdaptiveSource() override;
  AdaptiveSource(const AdaptiveSource&) = delete;
  AdaptiveSource& operator=(const AdaptiveSource&) = delete;

  void Open(std::shared_ptr<SampleSink> sink) override;
  void RequestSamples(penumbra::SeekTicket ticket, uint32_t track_id,
                      size_t max_samples) override;
  [[nodiscard]] bool SelectAudioTrack(std::string_view id) override;
  [[nodiscard]] bool SelectVideoTrack(std::string_view id) override;
  [[nodiscard]] bool ClearVideoTrackSelection() override;
  [[nodiscard]] bool RestartTrack(penumbra::SeekTicket ticket,
                                  uint32_t track_id,
                                  const TrackRestart& window) override;
  [[nodiscard]] VideoReplacement VideoReplacementBelow(int32_t height) override;
  [[nodiscard]] std::string SelectedAudioTrackId() const override;
  [[nodiscard]] std::string SelectedVideoTrackId() const override;
  [[nodiscard]] std::optional<absl::Time> DateAt(
      penumbra::MediaTime position) const override;
  [[nodiscard]] std::optional<absl::Time> TimelineStartDate() const override;
  [[nodiscard]] absl::Status SelectRendition(fetch::StreamKind kind,
                                             const manifest::TrackId& track);
  [[nodiscard]] bool OnPlaylistFailover(fetch::StreamKind kind);
  [[nodiscard]] absl::Status UpdatePresentation(
      std::shared_ptr<const manifest::Presentation> presentation);
  [[nodiscard]] SeekPoint ResolveSeek(penumbra::MediaTime position,
                                      SeekMode mode,
                                      FastSeekSnap snap) const override;
  void Seek(penumbra::SeekTicket ticket,
            penumbra::MediaTime decode_position) override;
  void SetEvidenceRecorder(
      const std::shared_ptr<penumbra::EvidenceRecorder>& recorder) override;
  void Close() override;

 private:
  class Impl;
  explicit AdaptiveSource(std::shared_ptr<Impl> impl);

  std::shared_ptr<Impl> impl_;
};

}

#endif
