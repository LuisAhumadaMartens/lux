#include "umbra/pipeline/sample_store.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/stream_info.h"

namespace umbra::pipeline {
namespace {

penumbra::MediaTime StartTime(const penumbra::EncodedSample& sample) {
  const auto start =
      penumbra::ToMediaTime(sample.pts, penumbra::Rounding::kNearest);
  if (!start.has_value() || !start->is_finite()) {
    return penumbra::MediaTime::Unknown();
  }
  return *start;
}

penumbra::MediaTime EndTime(const penumbra::EncodedSample& sample,
                            penumbra::MediaTime start) {
  if (!start.is_finite()) {
    return penumbra::MediaTime::Unknown();
  }
  const auto length =
      penumbra::ToTimeDelta(sample.duration, penumbra::Rounding::kNearest);
  if (length.has_value() && length->is_finite() &&
      *length > penumbra::TimeDelta::Zero()) {
    return start + *length;
  }
  return start;
}

}

void SampleStore::SetTracks(
    const std::vector<penumbra::StreamConfig>& streams) {
  tracks_.clear();
  for (const penumbra::StreamConfig& stream : streams) {
    if (Find(stream.info.track_id) != nullptr) {
      continue;
    }
    Track track;
    track.track_id = stream.info.track_id;
    track.type = stream.info.type();
    tracks_.push_back(std::move(track));
  }
}

void SampleStore::Clear() {
  for (Track& track : tracks_) {
    track.entries.clear();
    track.cursor = 0;
    track.buffered_end = penumbra::MediaTime::Unknown();
    track.bytes = 0;
    track.ended = false;
  }
}

SampleStore::Track* SampleStore::Find(std::uint32_t track_id) {
  const auto it = std::ranges::find_if(tracks_, [track_id](const Track& track) {
    return track.track_id == track_id;
  });
  return it == tracks_.end() ? nullptr : &*it;
}

const SampleStore::Track* SampleStore::Find(std::uint32_t track_id) const {
  const auto it = std::ranges::find_if(tracks_, [track_id](const Track& track) {
    return track.track_id == track_id;
  });
  return it == tracks_.end() ? nullptr : &*it;
}

absl::Status SampleStore::Append(std::uint32_t track_id,
                                 std::vector<penumbra::EncodedSample> samples) {
  Track* track = Find(track_id);
  if (track == nullptr) {
    return absl::InvalidArgumentError("unknown track");
  }
  if (track->ended) {
    return absl::FailedPreconditionError("track has ended");
  }
  if (std::ranges::any_of(samples,
                          [track_id](const penumbra::EncodedSample& sample) {
                            return sample.track_id != track_id;
                          })) {
    return absl::InvalidArgumentError("sample belongs to another track");
  }
  for (penumbra::EncodedSample& sample : samples) {
    Entry entry;
    entry.start = StartTime(sample);
    entry.end = EndTime(sample, entry.start);
    track->bytes += sample.data.size();
    if (entry.end.is_finite() &&
        (!track->buffered_end.is_finite() || entry.end > track->buffered_end)) {
      track->buffered_end = entry.end;
    }
    entry.sample = std::move(sample);
    track->entries.push_back(std::move(entry));
  }
  return absl::OkStatus();
}

absl::Status SampleStore::MarkEnded(std::uint32_t track_id) {
  Track* track = Find(track_id);
  if (track == nullptr) {
    return absl::InvalidArgumentError("unknown track");
  }
  track->ended = true;
  return absl::OkStatus();
}

std::vector<penumbra::EncodedSample> SampleStore::Read(
    std::uint32_t track_id, std::size_t max_samples) {
  std::vector<penumbra::EncodedSample> samples;
  Track* track = Find(track_id);
  if (track == nullptr) {
    return samples;
  }
  const std::size_t count =
      std::min(max_samples, track->entries.size() - track->cursor);
  samples.reserve(count);
  for (std::size_t index = 0; index < count; ++index) {
    samples.push_back(track->entries[track->cursor + index].sample);
  }
  track->cursor += count;
  return samples;
}

bool SampleStore::HasUnread(std::uint32_t track_id) const {
  const Track* track = Find(track_id);
  return track != nullptr && track->cursor < track->entries.size();
}

bool SampleStore::AtEnd(std::uint32_t track_id) const {
  const Track* track = Find(track_id);
  return track != nullptr && track->ended &&
         track->cursor == track->entries.size();
}

penumbra::MediaTime SampleStore::StartOf(const Track& track) {
  for (const Entry& entry : track.entries) {
    if (entry.start.is_finite()) {
      return entry.start;
    }
  }
  return penumbra::MediaTime::Unknown();
}

std::optional<SampleStore::TrackLevel> SampleStore::Level(
    std::uint32_t track_id) const {
  const Track* track = Find(track_id);
  if (track == nullptr) {
    return std::nullopt;
  }
  return TrackLevel{.buffered_start = StartOf(*track),
                    .buffered_end = track->buffered_end,
                    .retained_samples = track->entries.size(),
                    .unread_samples = track->entries.size() - track->cursor,
                    .bytes = track->bytes,
                    .ended = track->ended};
}

penumbra::TimeDelta SampleStore::Ahead(penumbra::MediaTime position) const {
  if (tracks_.empty() || !position.is_finite()) {
    return penumbra::TimeDelta::Zero();
  }
  penumbra::TimeDelta ahead = penumbra::TimeDelta::Infinite();
  for (const Track& track : tracks_) {
    if (track.ended) {
      continue;
    }
    penumbra::TimeDelta buffered = penumbra::TimeDelta::Zero();
    if (track.buffered_end.is_finite()) {
      buffered =
          std::max(track.buffered_end - position, penumbra::TimeDelta::Zero());
    }
    ahead = std::min(ahead, buffered);
  }
  return ahead;
}

std::optional<SampleStore::Range> SampleStore::BufferedRange() const {
  std::optional<penumbra::MediaTime> start;
  std::optional<penumbra::MediaTime> open_end;
  std::optional<penumbra::MediaTime> closed_end;
  for (const Track& track : tracks_) {
    const penumbra::MediaTime track_start = StartOf(track);
    if (!track_start.is_finite() || !track.buffered_end.is_finite()) {
      return std::nullopt;
    }
    start = start.has_value() ? std::max(*start, track_start) : track_start;
    if (track.ended) {
      closed_end = closed_end.has_value()
                       ? std::max(*closed_end, track.buffered_end)
                       : track.buffered_end;
    } else {
      open_end = open_end.has_value() ? std::min(*open_end, track.buffered_end)
                                      : track.buffered_end;
    }
  }
  const std::optional<penumbra::MediaTime> end =
      open_end.has_value() ? open_end : closed_end;
  if (!start.has_value() || !end.has_value() || *end < *start) {
    return std::nullopt;
  }
  return Range{.start = *start, .end = *end};
}

std::uint64_t SampleStore::Bytes(penumbra::StreamType type) const {
  std::uint64_t total = 0;
  for (const Track& track : tracks_) {
    if (track.type == type) {
      total += track.bytes;
    }
  }
  return total;
}

std::uint64_t SampleStore::EvictBefore(penumbra::MediaTime cutoff) {
  if (!cutoff.is_finite()) {
    return 0;
  }
  std::uint64_t evicted = 0;
  for (Track& track : tracks_) {
    std::size_t keep_from = 0;
    for (std::size_t index = 0; index < track.cursor; ++index) {
      const Entry& entry = track.entries[index];
      if (entry.sample.key_frame && entry.start.is_finite() &&
          entry.start <= cutoff) {
        keep_from = index;
      }
    }
    for (std::size_t index = 0; index < keep_from; ++index) {
      const std::uint64_t bytes = track.entries.front().sample.data.size();
      evicted += bytes;
      track.bytes -= bytes;
      track.entries.pop_front();
    }
    track.cursor -= keep_from;
  }
  return evicted;
}

std::optional<std::size_t> SampleStore::RestartIndex(
    const Track& track, penumbra::MediaTime position) {
  if (!track.buffered_end.is_finite() || position > track.buffered_end ||
      (position == track.buffered_end && !track.ended)) {
    return std::nullopt;
  }
  std::optional<std::size_t> restart;
  for (std::size_t index = 0; index < track.entries.size(); ++index) {
    const Entry& entry = track.entries[index];
    if (entry.sample.key_frame && entry.start.is_finite() &&
        entry.start <= position) {
      restart = index;
    }
  }
  return restart;
}

bool SampleStore::Covers(penumbra::MediaTime position) const {
  if (tracks_.empty() || !position.is_finite()) {
    return false;
  }
  return std::ranges::all_of(tracks_, [position](const Track& track) {
    const penumbra::MediaTime start = StartOf(track);
    return start.is_finite() && track.buffered_end.is_finite() &&
           start <= position && position <= track.buffered_end &&
           (position < track.buffered_end || track.ended);
  });
}

bool SampleStore::Rewind(penumbra::MediaTime position) {
  if (tracks_.empty() || !position.is_finite()) {
    return false;
  }
  std::vector<std::size_t> cursors;
  cursors.reserve(tracks_.size());
  for (const Track& track : tracks_) {
    const std::optional<std::size_t> restart = RestartIndex(track, position);
    if (!restart.has_value()) {
      return false;
    }
    cursors.push_back(*restart);
  }
  for (std::size_t index = 0; index < tracks_.size(); ++index) {
    tracks_[index].cursor = cursors[index];
  }
  return true;
}

}
