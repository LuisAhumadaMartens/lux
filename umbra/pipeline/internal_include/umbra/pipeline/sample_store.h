#ifndef UMBRA_PIPELINE_SAMPLE_STORE_H_
#define UMBRA_PIPELINE_SAMPLE_STORE_H_

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/stream_info.h"
#include "umbra/pipeline/sample_rendition.h"

namespace umbra::pipeline {

class SampleStore {
 public:
  using SampleGate = std::function<bool(const penumbra::EncodedSample&)>;
  using SpliceGate = std::function<bool(penumbra::MediaTime at, bool recalled)>;

  struct TrackLevel {
    penumbra::MediaTime buffered_start = penumbra::MediaTime::Unknown();
    penumbra::MediaTime buffered_end = penumbra::MediaTime::Unknown();
    penumbra::MediaTime read_end = penumbra::MediaTime::Unknown();
    std::size_t retained_samples = 0;
    std::size_t unread_samples = 0;
    std::uint64_t bytes = 0;
    bool ended = false;
    bool replacing = false;
  };

  struct Splice {
    bool joined = false;
    bool recalled = false;
    penumbra::MediaTime at = penumbra::MediaTime::Unknown();
    std::size_t dropped = 0;
  };

  struct Range {
    penumbra::MediaTime start;
    penumbra::MediaTime end;
  };

  struct AccessPoints {
    std::optional<penumbra::MediaTime> before;
    std::optional<penumbra::MediaTime> after;
  };

  struct ReadMark {
    std::size_t cursor = 0;
    penumbra::MediaTime read_end = penumbra::MediaTime::Unknown();
    std::shared_ptr<const penumbra::StreamInfo> delivered;
    std::shared_ptr<const SampleRendition> delivered_rendition;
  };

  void SetTracks(const std::vector<penumbra::StreamConfig>& streams);
  void Clear();

  absl::Status Append(std::uint32_t track_id,
                      std::vector<penumbra::EncodedSample> samples,
                      SampleRenditions renditions = {});
  absl::Status MarkEnded(std::uint32_t track_id);
  [[nodiscard]] std::vector<penumbra::EncodedSample> Read(
      std::uint32_t track_id, std::size_t max_samples,
      std::vector<SampleRenditionChange>* changes = nullptr,
      const SampleGate& ready = {});

  [[nodiscard]] ReadMark Mark(std::uint32_t track_id) const;
  void Restore(std::uint32_t track_id, ReadMark mark);

  absl::Status BeginReplacement(std::uint32_t track_id);
  [[nodiscard]] bool Replacing(std::uint32_t track_id) const;
  [[nodiscard]] absl::StatusOr<Splice> AppendReplacement(
      std::uint32_t track_id, std::vector<penumbra::EncodedSample> samples,
      std::optional<penumbra::MediaTime> recall_from,
      SampleRenditions renditions = {}, const SpliceGate& accept = {});
  void ResetDeliveredConfigurations(
      const std::vector<penumbra::StreamConfig>& opened);

  [[nodiscard]] bool HasUnread(std::uint32_t track_id) const;
  [[nodiscard]] bool AtEnd(std::uint32_t track_id) const;
  [[nodiscard]] std::optional<TrackLevel> Level(std::uint32_t track_id) const;
  [[nodiscard]] bool HasVideoHeightAtLeast(std::uint32_t track_id,
                                           std::int32_t height,
                                           penumbra::MediaTime from) const;
  [[nodiscard]] penumbra::TimeDelta Ahead(penumbra::MediaTime position) const;
  [[nodiscard]] std::optional<Range> BufferedRange() const;
  [[nodiscard]] penumbra::MediaTime ClampToEnd(
      penumbra::MediaTime position) const;
  [[nodiscard]] std::uint64_t Bytes(penumbra::StreamType type) const;

  [[nodiscard]] std::uint64_t EvictBefore(penumbra::MediaTime cutoff);
  [[nodiscard]] bool Covers(penumbra::MediaTime position) const;
  [[nodiscard]] bool Rewind(penumbra::MediaTime position);
  [[nodiscard]] std::shared_ptr<const penumbra::StreamInfo> NextConfiguration(
      std::uint32_t track_id) const;
  [[nodiscard]] std::optional<AccessPoints> VideoAccessPointsAround(
      penumbra::MediaTime position) const;

 private:
  struct Entry {
    penumbra::EncodedSample sample;
    penumbra::MediaTime start = penumbra::MediaTime::Unknown();
    penumbra::MediaTime end = penumbra::MediaTime::Unknown();
    std::shared_ptr<const penumbra::StreamInfo> configuration;
    std::shared_ptr<const SampleRendition> rendition;
  };

  struct Track {
    std::uint32_t track_id = 0;
    penumbra::StreamType type = penumbra::StreamType::kVideo;
    std::deque<Entry> entries;
    std::size_t cursor = 0;
    penumbra::MediaTime buffered_end = penumbra::MediaTime::Unknown();
    penumbra::MediaTime read_end = penumbra::MediaTime::Unknown();
    penumbra::MediaTime rewind_floor = penumbra::MediaTime::Unknown();
    std::uint64_t bytes = 0;
    bool ended = false;
    bool replacing = false;
    bool replacement_announced = false;
    std::shared_ptr<const penumbra::StreamInfo> announced;
    std::shared_ptr<const penumbra::StreamInfo> delivered;
    std::shared_ptr<const SampleRendition> delivered_rendition;
  };

  [[nodiscard]] Track* Find(std::uint32_t track_id);
  [[nodiscard]] const Track* Find(std::uint32_t track_id) const;
  [[nodiscard]] static penumbra::MediaTime StartOf(const Track& track);
  [[nodiscard]] static std::optional<std::size_t> RestartIndex(
      const Track& track, penumbra::MediaTime position);
  [[nodiscard]] static std::size_t FirstAtOrAfter(const Track& track,
                                                  penumbra::MediaTime time);
  static void Store(Track& track, penumbra::EncodedSample sample,
                    std::shared_ptr<const SampleRendition> rendition);
  static void Recompute(Track& track);

  std::vector<Track> tracks_;
};

}

#endif
