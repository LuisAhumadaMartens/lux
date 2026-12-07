#ifndef UMBRA_PIPELINE_SAMPLE_STORE_H_
#define UMBRA_PIPELINE_SAMPLE_STORE_H_

#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <vector>

#include "absl/status/status.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/stream_info.h"

namespace umbra::pipeline {

class SampleStore {
 public:
  struct TrackLevel {
    penumbra::MediaTime buffered_start = penumbra::MediaTime::Unknown();
    penumbra::MediaTime buffered_end = penumbra::MediaTime::Unknown();
    std::size_t retained_samples = 0;
    std::size_t unread_samples = 0;
    std::uint64_t bytes = 0;
    bool ended = false;
  };

  struct Range {
    penumbra::MediaTime start;
    penumbra::MediaTime end;
  };

  void SetTracks(const std::vector<penumbra::StreamConfig>& streams);
  void Clear();

  absl::Status Append(std::uint32_t track_id,
                      std::vector<penumbra::EncodedSample> samples);
  absl::Status MarkEnded(std::uint32_t track_id);
  [[nodiscard]] std::vector<penumbra::EncodedSample> Read(
      std::uint32_t track_id, std::size_t max_samples);

  [[nodiscard]] bool HasUnread(std::uint32_t track_id) const;
  [[nodiscard]] bool AtEnd(std::uint32_t track_id) const;
  [[nodiscard]] std::optional<TrackLevel> Level(std::uint32_t track_id) const;
  [[nodiscard]] penumbra::TimeDelta Ahead(penumbra::MediaTime position) const;
  [[nodiscard]] std::optional<Range> BufferedRange() const;
  [[nodiscard]] std::uint64_t Bytes(penumbra::StreamType type) const;

  [[nodiscard]] std::uint64_t EvictBefore(penumbra::MediaTime cutoff);
  [[nodiscard]] bool Covers(penumbra::MediaTime position) const;
  [[nodiscard]] bool Rewind(penumbra::MediaTime position);

 private:
  struct Entry {
    penumbra::EncodedSample sample;
    penumbra::MediaTime start = penumbra::MediaTime::Unknown();
    penumbra::MediaTime end = penumbra::MediaTime::Unknown();
  };

  struct Track {
    std::uint32_t track_id = 0;
    penumbra::StreamType type = penumbra::StreamType::kVideo;
    std::deque<Entry> entries;
    std::size_t cursor = 0;
    penumbra::MediaTime buffered_end = penumbra::MediaTime::Unknown();
    std::uint64_t bytes = 0;
    bool ended = false;
  };

  [[nodiscard]] Track* Find(std::uint32_t track_id);
  [[nodiscard]] const Track* Find(std::uint32_t track_id) const;
  [[nodiscard]] static penumbra::MediaTime StartOf(const Track& track);
  [[nodiscard]] static std::optional<std::size_t> RestartIndex(
      const Track& track, penumbra::MediaTime position);

  std::vector<Track> tracks_;
};

}

#endif
