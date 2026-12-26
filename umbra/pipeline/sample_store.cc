#include "umbra/pipeline/sample_store.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/stream_info.h"
#include "umbra/pipeline/sample_rendition.h"
#include "umbra/pipeline/stream_configuration.h"

namespace umbra::pipeline {
namespace {

absl::Status CheckReplacement(std::uint32_t track_id,
                              std::span<const penumbra::EncodedSample> samples,
                              std::optional<penumbra::MediaTime> recall_from,
                              std::size_t renditions) {
  if (recall_from.has_value() && !recall_from->is_finite()) {
    return absl::InvalidArgumentError("recall position is not finite");
  }
  if (renditions != 0 && renditions != samples.size()) {
    return absl::InvalidArgumentError(
        "rendition provenance must match samples");
  }
  if (std::ranges::any_of(samples,
                          [track_id](const penumbra::EncodedSample& sample) {
                            return sample.track_id != track_id;
                          })) {
    return absl::InvalidArgumentError("sample belongs to another track");
  }
  return absl::OkStatus();
}

std::shared_ptr<const SampleRendition> RenditionAt(SampleRenditions renditions,
                                                   std::size_t index) {
  return renditions.empty() ? nullptr : renditions[index];
}

penumbra::MediaTime StartTime(const penumbra::EncodedSample& sample) {
  const auto start =
      penumbra::ToMediaTime(sample.pts, penumbra::Rounding::kNearest);
  if (!start.has_value() || !start->is_finite()) {
    return penumbra::MediaTime::Unknown();
  }
  return *start;
}

std::optional<penumbra::MediaTime> AccessPointTime(
    const penumbra::EncodedSample& sample) {
  if (!sample.key_frame) {
    return std::nullopt;
  }
  const auto time = penumbra::ToMediaTime(sample.pts, penumbra::Rounding::kUp);
  return time.has_value() && time->is_finite() ? time : std::nullopt;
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
    track.announced = std::make_shared<const penumbra::StreamInfo>(stream.info);
    track.delivered = track.announced;
    tracks_.push_back(std::move(track));
  }
}

void SampleStore::Clear() {
  for (Track& track : tracks_) {
    track.entries.clear();
    track.cursor = 0;
    track.buffered_end = penumbra::MediaTime::Unknown();
    track.read_end = penumbra::MediaTime::Unknown();
    track.rewind_floor = penumbra::MediaTime::Unknown();
    track.bytes = 0;
    track.ended = false;
    track.replacing = false;
    track.replacement_announced = false;
    track.announced = nullptr;
    track.delivered_rendition.reset();
  }
}

void SampleStore::ResetDeliveredConfigurations(
    const std::vector<penumbra::StreamConfig>& opened) {
  for (const penumbra::StreamConfig& stream : opened) {
    if (Track* track = Find(stream.info.track_id); track != nullptr) {
      track->delivered =
          std::make_shared<const penumbra::StreamInfo>(stream.info);
      track->delivered_rendition.reset();
    }
  }
}

SampleStore::ReadMark SampleStore::Mark(std::uint32_t track_id) const {
  const Track* track = Find(track_id);
  if (track == nullptr) {
    return {};
  }
  return {.cursor = track->cursor,
          .read_end = track->read_end,
          .delivered = track->delivered,
          .delivered_rendition = track->delivered_rendition};
}

void SampleStore::Restore(std::uint32_t track_id, ReadMark mark) {
  Track* track = Find(track_id);
  if (track == nullptr) {
    return;
  }
  track->cursor = mark.cursor;
  track->read_end = mark.read_end;
  track->delivered = std::move(mark.delivered);
  track->delivered_rendition = std::move(mark.delivered_rendition);
}

void SampleStore::Store(Track& track, penumbra::EncodedSample sample,
                        std::shared_ptr<const SampleRendition> rendition) {
  if (sample.config_change != nullptr) {
    track.announced = sample.config_change;
  }
  Entry entry;
  entry.start = StartTime(sample);
  entry.end = EndTime(sample, entry.start);
  entry.configuration = track.announced;
  entry.rendition = std::move(rendition);
  track.bytes += sample.data.size();
  if (entry.end.is_finite() &&
      (!track.buffered_end.is_finite() || entry.end > track.buffered_end)) {
    track.buffered_end = entry.end;
  }
  entry.sample = std::move(sample);
  track.entries.push_back(std::move(entry));
}

void SampleStore::Recompute(Track& track) {
  track.buffered_end = penumbra::MediaTime::Unknown();
  track.read_end = penumbra::MediaTime::Unknown();
  for (std::size_t index = 0; index < track.entries.size(); ++index) {
    const penumbra::MediaTime end = track.entries[index].end;
    if (!end.is_finite()) {
      continue;
    }
    if (!track.buffered_end.is_finite() || end > track.buffered_end) {
      track.buffered_end = end;
    }
    if (index < track.cursor &&
        (!track.read_end.is_finite() || end > track.read_end)) {
      track.read_end = end;
    }
  }
}

std::size_t SampleStore::FirstAtOrAfter(const Track& track,
                                        penumbra::MediaTime time) {
  for (std::size_t index = 0; index < track.entries.size(); ++index) {
    const penumbra::MediaTime start = track.entries[index].start;
    if (start.is_finite() && start >= time) {
      return index;
    }
  }
  return track.entries.size();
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
                                 std::vector<penumbra::EncodedSample> samples,
                                 SampleRenditions renditions) {
  Track* track = Find(track_id);
  if (track == nullptr) {
    return absl::InvalidArgumentError("unknown track");
  }
  if (track->replacing) {
    return absl::FailedPreconditionError("track is being replaced");
  }
  if (track->ended) {
    return absl::FailedPreconditionError("track has ended");
  }
  if (!renditions.empty() && renditions.size() != samples.size()) {
    return absl::InvalidArgumentError(
        "rendition provenance must match samples");
  }
  if (std::ranges::any_of(samples,
                          [track_id](const penumbra::EncodedSample& sample) {
                            return sample.track_id != track_id;
                          })) {
    return absl::InvalidArgumentError("sample belongs to another track");
  }
  if (track->announced == nullptr && !samples.empty() &&
      samples.front().config_change == nullptr) {
    return absl::InvalidArgumentError("sample states no configuration");
  }
  for (std::size_t index = 0; index < samples.size(); ++index) {
    Store(*track, std::move(samples[index]), RenditionAt(renditions, index));
  }
  return absl::OkStatus();
}

absl::Status SampleStore::BeginReplacement(std::uint32_t track_id) {
  Track* track = Find(track_id);
  if (track == nullptr) {
    return absl::InvalidArgumentError("unknown track");
  }
  track->replacing = true;
  track->replacement_announced = false;
  return absl::OkStatus();
}

bool SampleStore::Replacing(std::uint32_t track_id) const {
  const Track* track = Find(track_id);
  return track != nullptr && track->replacing;
}

absl::StatusOr<SampleStore::Splice> SampleStore::AppendReplacement(
    std::uint32_t track_id, std::vector<penumbra::EncodedSample> samples,
    std::optional<penumbra::MediaTime> recall_from, SampleRenditions renditions,
    const SpliceGate& accept) {
  Track* track = Find(track_id);
  if (track == nullptr) {
    return absl::InvalidArgumentError("unknown track");
  }
  if (!track->replacing) {
    return absl::FailedPreconditionError("track is not being replaced");
  }
  if (absl::Status status =
          CheckReplacement(track_id, samples, recall_from, renditions.size());
      !status.ok()) {
    return status;
  }
  const std::size_t limit =
      recall_from.has_value()
          ? std::min(track->cursor, FirstAtOrAfter(*track, *recall_from))
          : track->cursor;
  for (std::size_t index = 0; index < samples.size(); ++index) {
    const penumbra::EncodedSample& candidate = samples[index];
    if (candidate.config_change != nullptr) {
      track->announced = candidate.config_change;
      track->replacement_announced = true;
    }
    const penumbra::MediaTime start = StartTime(candidate);
    if (!candidate.key_frame || !start.is_finite()) {
      continue;
    }
    const std::size_t cut = FirstAtOrAfter(*track, start);
    if (cut < limit) {
      continue;
    }
    if (!track->replacement_announced) {
      return absl::InvalidArgumentError("replacement carries no configuration");
    }
    const bool recalled = cut < track->cursor;
    if (accept && !accept(start, recalled)) {
      continue;
    }
    while (track->entries.size() > cut) {
      track->bytes -= track->entries.back().sample.data.size();
      track->entries.pop_back();
    }
    track->cursor = std::min(track->cursor, cut);
    if (recalled) {
      track->delivered = nullptr;
      track->delivered_rendition.reset();
    }
    Recompute(*track);
    track->ended = false;
    track->replacing = false;
    track->replacement_announced = false;
    track->rewind_floor = start;
    for (std::size_t rest = index; rest < samples.size(); ++rest) {
      Store(*track, std::move(samples[rest]), RenditionAt(renditions, rest));
    }
    return Splice{
        .joined = true, .recalled = recalled, .at = start, .dropped = index};
  }
  return Splice{.joined = false,
                .recalled = false,
                .at = penumbra::MediaTime::Unknown(),
                .dropped = samples.size()};
}

absl::Status SampleStore::MarkEnded(std::uint32_t track_id) {
  Track* track = Find(track_id);
  if (track == nullptr) {
    return absl::InvalidArgumentError("unknown track");
  }
  if (track->replacing) {
    if (!track->ended) {
      return absl::AbortedError("replacement ended before it joined");
    }
    track->replacing = false;
    track->replacement_announced = false;
    return absl::OkStatus();
  }
  track->ended = true;
  return absl::OkStatus();
}

std::vector<penumbra::EncodedSample> SampleStore::Read(
    std::uint32_t track_id, std::size_t max_samples,
    std::vector<SampleRenditionChange>* changes, const SampleGate& ready) {
  std::vector<penumbra::EncodedSample> samples;
  Track* track = Find(track_id);
  if (track == nullptr) {
    return samples;
  }
  const std::size_t count =
      std::min(max_samples, track->entries.size() - track->cursor);
  samples.reserve(count);
  std::size_t read = 0;
  for (; read < count; ++read) {
    const Entry& entry = track->entries[track->cursor + read];
    if (ready && !ready(entry.sample)) {
      break;
    }
    penumbra::EncodedSample sample = entry.sample;
    const bool reconfigure =
        track->delivered == nullptr ||
        (entry.configuration != track->delivered &&
         !SameStreamConfiguration(*entry.configuration, *track->delivered));
    sample.config_change = reconfigure ? entry.configuration : nullptr;
    track->delivered = entry.configuration;
    if (changes != nullptr && entry.rendition != nullptr &&
        track->delivered_rendition != entry.rendition &&
        (track->delivered_rendition == nullptr ||
         *track->delivered_rendition != *entry.rendition)) {
      const auto time =
          penumbra::ToMediaTime(sample.pts.is_known() ? sample.pts : sample.dts,
                                penumbra::Rounding::kNearest);
      const SampleRendition& rendition = *entry.rendition;
      changes->push_back(
          {.time = time.value_or(penumbra::MediaTime::Unknown()),
           .index = rendition.index,
           .bitrate = rendition.bitrate,
           .period = rendition.period,
           .new_variant = track->delivered_rendition == nullptr ||
                          !track->delivered_rendition->SameVariant(rendition)});
    }
    track->delivered_rendition = entry.rendition;
    if (entry.end.is_finite() &&
        (!track->read_end.is_finite() || entry.end > track->read_end)) {
      track->read_end = entry.end;
    }
    samples.push_back(std::move(sample));
  }
  track->cursor += read;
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
                    .read_end = track->read_end,
                    .retained_samples = track->entries.size(),
                    .unread_samples = track->entries.size() - track->cursor,
                    .bytes = track->bytes,
                    .ended = track->ended,
                    .replacing = track->replacing};
}

bool SampleStore::HasVideoHeightAtLeast(std::uint32_t track_id,
                                        std::int32_t height,
                                        penumbra::MediaTime from) const {
  const Track* track = Find(track_id);
  if (track == nullptr || track->type != penumbra::StreamType::kVideo ||
      !from.is_finite()) {
    return false;
  }
  return std::ranges::any_of(track->entries, [&](const Entry& entry) {
    if (!entry.start.is_finite() || entry.start < from ||
        entry.configuration == nullptr) {
      return false;
    }
    const auto* video =
        std::get_if<penumbra::VideoInfo>(&entry.configuration->format);
    return video != nullptr && video->coded_height >= height;
  });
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

penumbra::MediaTime SampleStore::ClampToEnd(
    penumbra::MediaTime position) const {
  penumbra::MediaTime end = position;
  for (const Track& track : tracks_) {
    if (!track.ended || !track.buffered_end.is_finite()) {
      return position;
    }
    end = std::min(end, track.buffered_end);
  }
  return end;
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
    if (keep_from > 0) {
      Recompute(track);
    }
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
  std::optional<penumbra::MediaTime> latest;
  for (std::size_t index = 0; index < track.entries.size(); ++index) {
    const auto time = AccessPointTime(track.entries[index].sample);
    if (time.has_value() && *time <= position &&
        (!latest.has_value() || *time >= *latest)) {
      latest = time;
      restart = index;
    }
  }
  if (restart.has_value() && track.rewind_floor.is_finite() &&
      track.entries[*restart].start < track.rewind_floor) {
    return std::nullopt;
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

std::optional<SampleStore::AccessPoints> SampleStore::VideoAccessPointsAround(
    penumbra::MediaTime position) const {
  if (!Covers(position) || std::ranges::any_of(tracks_, &Track::replacing)) {
    return std::nullopt;
  }
  const auto video =
      std::ranges::find(tracks_, penumbra::StreamType::kVideo, &Track::type);
  if (video == tracks_.end()) {
    return std::nullopt;
  }
  AccessPoints points;
  bool covered = video->ended && position == video->buffered_end;
  for (const Entry& entry : video->entries) {
    covered = covered || (entry.start.is_finite() && entry.start <= position &&
                          (entry.start == position ||
                           (entry.end.is_finite() && position < entry.end)));
    const auto time = AccessPointTime(entry.sample);
    if (!time.has_value()) {
      continue;
    }
    if (*time <= position &&
        (!points.before.has_value() || *time > *points.before)) {
      points.before = *time;
    } else if (*time > position &&
               (!points.after.has_value() || *time < *points.after)) {
      points.after = *time;
    }
  }
  if (!covered ||
      (points.before.has_value() && video->rewind_floor.is_finite() &&
       *points.before < video->rewind_floor)) {
    return std::nullopt;
  }
  return points;
}

std::shared_ptr<const penumbra::StreamInfo> SampleStore::NextConfiguration(
    std::uint32_t track_id) const {
  const auto track = std::ranges::find(tracks_, track_id, &Track::track_id);
  if (track == tracks_.end() || track->cursor >= track->entries.size()) {
    return nullptr;
  }
  return track->entries[track->cursor].configuration;
}

bool SampleStore::Rewind(penumbra::MediaTime position) {
  if (tracks_.empty() || !position.is_finite() ||
      std::ranges::any_of(tracks_, &Track::replacing)) {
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
    tracks_[index].delivered_rendition.reset();
    Recompute(tracks_[index]);
  }
  return true;
}

}
