#ifndef UMBRA_PIPELINE_SAMPLE_SOURCE_H_
#define UMBRA_PIPELINE_SAMPLE_SOURCE_H_

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/time/time.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/evidence.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "umbra/base/error_detail.h"
#include "umbra/player/statistics.h"
#include "umbra/player/tracks.h"

namespace umbra::pipeline {

enum class SeekMode : uint8_t { kAccurate, kFast };

enum class FastSeekSnap : uint8_t { kPrevious, kNearest };

struct SeekPoint {
  penumbra::MediaTime presentation_time;
  penumbra::MediaTime decode_time;
};

struct SeekableRange {
  penumbra::MediaTime start;
  penumbra::MediaTime end;
};

struct TrackRestart {
  penumbra::MediaTime earliest;
  penumbra::MediaTime latest;
};

enum class VideoReplacement : uint8_t { kAvailable, kUnavailable, kUndecided };

struct AdaptationLimits {
  bool automatic = true;
  bool cap_to_display = true;
  penumbra::OutputConditions output;

  friend constexpr bool operator==(const AdaptationLimits&,
                                   const AdaptationLimits&) = default;
};

struct DeliveredMedia {
  penumbra::StreamType type = penumbra::StreamType::kVideo;
  std::string rendition_id;
  int64_t bitrate_bps = 0;
  uint64_t bytes = 0;
  penumbra::MediaTime start;
  penumbra::TimeDelta duration;
};

struct RenditionCap {
  int32_t height = 0;
  umbra::player::RenditionCapReason reason =
      umbra::player::RenditionCapReason::kDisplay;

  friend constexpr bool operator==(const RenditionCap&,
                                   const RenditionCap&) = default;
};

struct SourceDescription {
  std::vector<penumbra::StreamConfig> streams;
  std::vector<umbra::player::AudioTrack> audio_tracks;
  std::vector<umbra::player::VideoTrack> video_tracks;
  penumbra::MediaTime duration = penumbra::MediaTime::Unknown();
  std::optional<SeekableRange> seekable_range;
};

class SampleSink {
 public:
  virtual ~SampleSink() = default;
  [[nodiscard]] virtual std::optional<penumbra::MediaTime> PlaybackPosition(
      penumbra::SeekTicket ticket) const {
    static_cast<void>(ticket);
    return std::nullopt;
  }
  [[nodiscard]] virtual std::optional<double> PlaybackRate(
      penumbra::SeekTicket ticket) const {
    static_cast<void>(ticket);
    return std::nullopt;
  }
  [[nodiscard]] virtual bool TakeBufferStarvation(penumbra::SeekTicket ticket) {
    static_cast<void>(ticket);
    return false;
  }
  [[nodiscard]] virtual std::optional<AdaptationLimits> AdaptationLimitsFor(
      penumbra::SeekTicket ticket) {
    static_cast<void>(ticket);
    return std::nullopt;
  }
  [[nodiscard]] virtual std::optional<AdaptationLimits>
  StartupAdaptationLimits() {
    return std::nullopt;
  }
  virtual void OnOpened(SourceDescription description) = 0;
  virtual void OnOpenFailed(base::ErrorDetail detail) = 0;
  virtual void OnTracksChanged(
      const std::vector<umbra::player::AudioTrack>& audio,
      const std::vector<umbra::player::VideoTrack>& video) {
    static_cast<void>(audio);
    static_cast<void>(video);
  }
  virtual void OnDurationChanged(penumbra::MediaTime duration) = 0;
  virtual void OnSeekableRangeChanged(std::optional<SeekableRange> range) {
    static_cast<void>(range);
  }
  virtual void OnSamples(penumbra::SeekTicket ticket, uint32_t track_id,
                         std::vector<penumbra::EncodedSample> samples) = 0;
  using SampleAcceptance = std::function<void(std::size_t)>;
  virtual void OnSamplesWithAcceptance(
      penumbra::SeekTicket ticket, uint32_t track_id,
      std::vector<penumbra::EncodedSample> samples,
      const SampleAcceptance& accepted) {
    accepted(0);
    OnSamples(ticket, track_id, std::move(samples));
  }
  virtual void OnEndOfStream(penumbra::SeekTicket ticket,
                             uint32_t track_id) = 0;
  virtual void OnMediaDelivered(penumbra::SeekTicket ticket, uint32_t track_id,
                                const DeliveredMedia& media) {
    static_cast<void>(ticket);
    static_cast<void>(track_id);
    static_cast<void>(media);
  }
  virtual void OnRenditionCap(penumbra::SeekTicket ticket,
                              const std::optional<RenditionCap>& cap) {
    static_cast<void>(ticket);
    static_cast<void>(cap);
  }
  virtual void OnSourceError(base::ErrorDetail detail) = 0;
};

class SampleSource {
 public:
  virtual ~SampleSource() = default;
  virtual void Open(std::shared_ptr<SampleSink> sink) = 0;
  virtual void RequestSamples(penumbra::SeekTicket ticket, uint32_t track_id,
                              size_t max_samples) = 0;
  [[nodiscard]] virtual SeekPoint ResolveSeek(penumbra::MediaTime position,
                                              SeekMode mode,
                                              FastSeekSnap snap) const = 0;
  [[nodiscard]] virtual bool ScansForAccessPoints() const { return false; }
  [[nodiscard]] virtual bool ResolveSeekByScanning(
      penumbra::MediaTime position, FastSeekSnap snap,
      std::function<void(SeekPoint)> resolved) {
    static_cast<void>(position);
    static_cast<void>(snap);
    const std::function<void(SeekPoint)> discarded = std::move(resolved);
    return false;
  }
  virtual void Seek(penumbra::SeekTicket ticket,
                    penumbra::MediaTime decode_position) = 0;
  [[nodiscard]] virtual bool SelectAudioTrack(std::string_view id) {
    static_cast<void>(id);
    return false;
  }
  [[nodiscard]] virtual bool SelectVideoTrack(std::string_view id) {
    static_cast<void>(id);
    return false;
  }
  [[nodiscard]] virtual bool ClearVideoTrackSelection() { return false; }
  [[nodiscard]] virtual bool RestartTrack(penumbra::SeekTicket ticket,
                                          uint32_t track_id,
                                          const TrackRestart& window) {
    static_cast<void>(ticket);
    static_cast<void>(track_id);
    static_cast<void>(window);
    return false;
  }
  [[nodiscard]] virtual VideoReplacement VideoReplacementBelow(int32_t height) {
    static_cast<void>(height);
    return VideoReplacement::kUnavailable;
  }
  [[nodiscard]] virtual std::string SelectedAudioTrackId() const { return {}; }
  [[nodiscard]] virtual std::string SelectedVideoTrackId() const { return {}; }
  [[nodiscard]] virtual std::optional<absl::Time> DateAt(
      penumbra::MediaTime position) const {
    static_cast<void>(position);
    return std::nullopt;
  }
  [[nodiscard]] virtual std::optional<absl::Time> TimelineStartDate() const {
    return std::nullopt;
  }
  virtual void SetEvidenceRecorder(
      const std::shared_ptr<penumbra::EvidenceRecorder>& recorder) {
    static_cast<void>(recorder);
  }
  virtual void Close() = 0;
};

}

#endif
