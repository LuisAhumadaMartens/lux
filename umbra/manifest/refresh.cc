#include "umbra/manifest/refresh.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "umbra/manifest/ids.h"
#include "umbra/manifest/manifest_error.h"
#include "umbra/manifest/presentation.h"
#include "umbra/manifest/segment.h"
#include "umbra/manifest/segment_index.h"
#include "umbra/manifest/validate.h"

namespace umbra::manifest {
namespace {

absl::Status MergeHlsDateRanges(
    const Presentation& previous, Presentation& next,
    const std::function<void(std::string_view)>& warning_sink) {
  if (previous.protocol != Protocol::kHls) {
    return absl::OkStatus();
  }
  if (!previous.hls && !next.hls) {
    return absl::OkStatus();
  }
  HlsPresentationExtension merged =
      next.hls.value_or(previous.hls.value_or(HlsPresentationExtension{}));
  if (next.hls_strict_date_ranges.has_value()) {
    merged.strict_date_ranges = *next.hls_strict_date_ranges;
  }
  if (previous.hls) {
    for (const HlsDateRange& old_range : previous.hls->date_ranges) {
      const auto current = std::ranges::find_if(
          merged.date_ranges, [&old_range](const HlsDateRange& value) {
            return value.id == old_range.id;
          });
      if (current == merged.date_ranges.end()) {
        merged.date_ranges.push_back(old_range);
        continue;
      }
      absl::Status status = MergeHlsDateRange(
          old_range, *current, merged.strict_date_ranges, warning_sink);
      if (!status.ok()) {
        return status;
      }
    }
  }
  if (merged.strict_date_ranges) {
    for (const HlsDateRange& range : merged.date_ranges) {
      if (!HlsDateRangeEndOnNextValid(range)) {
        return InvalidManifest(absl::StrCat(
            "invalid EXT-X-DATERANGE END-ON-NEXT for ID ", range.id));
      }
    }
  }
  next.hls = std::move(merged);
  return absl::OkStatus();
}

template <typename Id, typename T>
std::map<Id, const std::shared_ptr<const T>*> IndexById(
    const std::vector<std::shared_ptr<const T>>& items) {
  std::map<Id, const std::shared_ptr<const T>*> index;
  for (const std::shared_ptr<const T>& item : items) {
    if (item != nullptr) {
      index.emplace(item->id, &item);
    }
  }
  return index;
}

std::optional<std::map<std::int64_t, std::int64_t>> HlsMediaSequences(
    const Presentation& presentation) {
  std::map<std::int64_t, std::int64_t> sequences;
  for (const auto& period : presentation.periods) {
    if (period == nullptr || period->switching_sets.size() != 1 ||
        period->switching_sets[0] == nullptr ||
        period->switching_sets[0]->id != HlsVideoSwitchingSetId() ||
        period->switching_sets[0]->tracks.size() != 1 ||
        period->switching_sets[0]->tracks[0] == nullptr) {
      return std::nullopt;
    }
    const Track& track = *period->switching_sets[0]->tracks[0];
    const SegmentIndex* index = track.segments.Index();
    if (index == nullptr || index->empty()) {
      return std::nullopt;
    }
    const std::int64_t discontinuity = index->At(0).discontinuity_sequence;
    if (track.id != TrackId(absl::StrCat("hls/media/", discontinuity))) {
      return std::nullopt;
    }
    for (std::size_t i = 0; i < index->size(); ++i) {
      const Segment segment = index->At(i);
      if (segment.discontinuity_sequence != discontinuity ||
          !sequences.emplace(segment.sequence_number, discontinuity).second) {
        return std::nullopt;
      }
    }
  }
  return sequences;
}

absl::Status ValidateHlsMediaDiscontinuities(const Presentation& previous,
                                             const Presentation& next) {
  if (previous.protocol != Protocol::kHls) {
    return absl::OkStatus();
  }
  const auto before = HlsMediaSequences(previous);
  const auto after = HlsMediaSequences(next);
  if (!before || !after) {
    return absl::OkStatus();
  }
  for (const auto& [sequence, discontinuity] : *after) {
    const auto found = before->find(sequence);
    if (found != before->end() && found->second != discontinuity) {
      return InvalidManifest(absl::StrCat(
          "a refresh changed the discontinuity of segment ", sequence));
    }
  }
  return absl::OkStatus();
}

absl::StatusOr<std::shared_ptr<const SegmentIndex>> RebaseDashTimeIndex(
    const SegmentIndex& before, std::shared_ptr<const SegmentIndex> next) {
  const auto* old_template = dynamic_cast<const TemplateSegmentIndex*>(&before);
  const auto* new_template =
      dynamic_cast<const TemplateSegmentIndex*>(next.get());
  if (old_template == nullptr || new_template == nullptr ||
      !old_template->UsesTimeOnly() || !new_template->UsesTimeOnly() ||
      old_template->empty() || new_template->empty()) {
    return next;
  }
  std::optional<std::int64_t> first =
      SequenceForStart(*old_template, new_template->Start());
  if (!first.has_value() && new_template->Start() >= old_template->End() &&
      old_template->LastSequenceNumber() <
          std::numeric_limits<std::int64_t>::max()) {
    first = old_template->LastSequenceNumber() + 1;
  }
  if (!first.has_value()) {
    return InvalidManifest(
        "a DASH time template refresh has no matching segment start");
  }
  auto rebased = new_template->WithFirstSequenceNumber(*first);
  if (!rebased.ok()) {
    return rebased.status();
  }
  return std::shared_ptr<const SegmentIndex>(*std::move(rebased));
}

absl::StatusOr<std::shared_ptr<const Track>> ShareTrack(
    const std::shared_ptr<const Track>& previous,
    const std::shared_ptr<const Track>& next, bool rebase_dash_time) {
  Track candidate = *next;
  const SegmentIndexProvider& before = previous->segments;
  if (next->segments.is_resolved()) {
    if (before.is_resolved()) {
      auto next_index = next->segments.SharedIndex();
      if (rebase_dash_time) {
        auto rebased = RebaseDashTimeIndex(*before.Index(), next_index);
        if (!rebased.ok()) {
          return rebased.status();
        }
        next_index = *std::move(rebased);
      }
      absl::StatusOr<std::shared_ptr<const SegmentIndex>> merged =
          MergeSegmentIndexes(before.SharedIndex(), next_index);
      if (!merged.ok()) {
        return merged.status();
      }
      candidate.segments = next->segments.WithIndex(*std::move(merged));
    }
  } else if (!next->IsMuxedAudio() && before.is_resolved() &&
             before.Location() == next->segments.Location()) {
    candidate.segments = next->segments.WithIndex(before.SharedIndex());
  }
  if (candidate == *previous) {
    return previous;
  }
  return Freeze(std::move(candidate));
}

absl::StatusOr<std::vector<std::shared_ptr<const Track>>> ShareTracks(
    const std::vector<std::shared_ptr<const Track>>& previous,
    const std::vector<std::shared_ptr<const Track>>& next,
    bool rebase_dash_time) {
  const auto before = IndexById<TrackId, Track>(previous);
  std::vector<std::shared_ptr<const Track>> shared;
  shared.reserve(next.size());
  for (const std::shared_ptr<const Track>& track : next) {
    if (track == nullptr) {
      shared.push_back(track);
      continue;
    }
    const auto found = before.find(track->id);
    if (found == before.end()) {
      shared.push_back(track);
      continue;
    }
    absl::StatusOr<std::shared_ptr<const Track>> result =
        ShareTrack(*found->second, track, rebase_dash_time);
    if (!result.ok()) {
      return result.status();
    }
    shared.push_back(*std::move(result));
  }
  return shared;
}

absl::StatusOr<std::shared_ptr<const SwitchingSet>> ShareSet(
    const std::shared_ptr<const SwitchingSet>& previous,
    const std::shared_ptr<const SwitchingSet>& next, bool rebase_dash_time) {
  absl::StatusOr<std::vector<std::shared_ptr<const Track>>> tracks =
      ShareTracks(previous->tracks, next->tracks, rebase_dash_time);
  if (!tracks.ok()) {
    return tracks.status();
  }
  SwitchingSet candidate = *next;
  candidate.tracks = *std::move(tracks);
  if (candidate == *previous) {
    return previous;
  }
  return Freeze(std::move(candidate));
}

absl::StatusOr<std::shared_ptr<const Period>> SharePeriod(
    const std::shared_ptr<const Period>& previous,
    const std::shared_ptr<const Period>& next, bool rebase_dash_time) {
  const auto before =
      IndexById<SwitchingSetId, SwitchingSet>(previous->switching_sets);
  Period candidate = *next;
  for (std::shared_ptr<const SwitchingSet>& set : candidate.switching_sets) {
    if (set == nullptr) {
      continue;
    }
    const auto found = before.find(set->id);
    if (found == before.end()) {
      continue;
    }
    absl::StatusOr<std::shared_ptr<const SwitchingSet>> result =
        ShareSet(*found->second, set, rebase_dash_time);
    if (!result.ok()) {
      return result.status();
    }
    set = *std::move(result);
  }
  absl::StatusOr<std::vector<std::shared_ptr<const Track>>> trick_play =
      ShareTracks(previous->trick_play, next->trick_play, rebase_dash_time);
  if (!trick_play.ok()) {
    return trick_play.status();
  }
  candidate.trick_play = *std::move(trick_play);
  if (candidate == *previous) {
    return previous;
  }
  return Freeze(std::move(candidate));
}

}

bool HlsDateRangeEndOnNextValid(const HlsDateRange& range) {
  const auto end_on_next = range.attributes.find("END-ON-NEXT");
  return end_on_next == range.attributes.end() ||
         (end_on_next->second == "YES" && range.attributes.contains("CLASS") &&
          !range.attributes.contains("END-DATE") &&
          !range.attributes.contains("DURATION"));
}

absl::Status MergeHlsDateRange(
    const HlsDateRange& previous, HlsDateRange& next, bool strict,
    const std::function<void(std::string_view)>& warning_sink) {
  for (const auto& [name, value] : previous.attributes) {
    const auto found = next.attributes.find(name);
    if (found == next.attributes.end()) {
      next.attributes.emplace(name, value);
    } else if (found->second != value && strict) {
      return InvalidManifest(
          absl::StrCat("conflicting EXT-X-DATERANGE attribute ", name,
                       " for ID ", previous.id));
    } else if (found->second != value && warning_sink) {
      const std::string message =
          absl::StrCat("conflicting EXT-X-DATERANGE value accepted for ID ",
                       previous.id, " attribute ", name);
      warning_sink(message);
    }
  }
  if (strict && !HlsDateRangeEndOnNextValid(next)) {
    return InvalidManifest(
        absl::StrCat("invalid EXT-X-DATERANGE END-ON-NEXT for ID ", next.id));
  }
  return absl::OkStatus();
}

absl::StatusOr<std::shared_ptr<const Presentation>> RefreshPresentation(
    const std::shared_ptr<const Presentation>& previous, Presentation next,
    const std::function<void(std::string_view)>& warning_sink) {
  if (previous == nullptr) {
    return BuildPresentation(std::move(next));
  }
  if (previous->protocol != next.protocol) {
    return InvalidManifest("a refresh changed the protocol");
  }
  if (previous->type == PresentationType::kStatic &&
      next.type == PresentationType::kDynamic) {
    return InvalidManifest("a finished presentation became live again");
  }
  if (absl::Status status = ValidateHlsMediaDiscontinuities(*previous, next);
      !status.ok()) {
    return status;
  }
  absl::Status date_range_status =
      MergeHlsDateRanges(*previous, next, warning_sink);
  if (!date_range_status.ok()) {
    return date_range_status;
  }
  const auto before = IndexById<PeriodId, Period>(previous->periods);
  for (std::shared_ptr<const Period>& period : next.periods) {
    if (period == nullptr) {
      continue;
    }
    const auto found = before.find(period->id);
    if (found == before.end()) {
      continue;
    }
    absl::StatusOr<std::shared_ptr<const Period>> result =
        SharePeriod(*found->second, period,
                    previous->protocol == Protocol::kDash &&
                        previous->type == PresentationType::kDynamic);
    if (!result.ok()) {
      return result.status();
    }
    period = *std::move(result);
  }
  if (SameContent(*previous, next)) {
    return previous;
  }
  next.generation = previous->generation + 1;
  return BuildPresentation(std::move(next));
}

namespace {

const Track* HlsMediaPeriodTrack(const Period* period) {
  if (period == nullptr || period->switching_sets.size() != 1 ||
      period->switching_sets[0] == nullptr ||
      period->switching_sets[0]->id != HlsVideoSwitchingSetId() ||
      period->switching_sets[0]->tracks.size() != 1 ||
      period->switching_sets[0]->tracks[0] == nullptr) {
    return nullptr;
  }
  const Track* track = period->switching_sets[0]->tracks[0].get();
  const SegmentIndex* index = track->segments.Index();
  if (index == nullptr || index->empty() ||
      track->id != TrackId(absl::StrCat("hls/media/",
                                        index->At(0).discontinuity_sequence))) {
    return nullptr;
  }
  return track;
}

}

std::shared_ptr<const Presentation> JoinHlsMediaPeriods(
    const std::shared_ptr<const Presentation>& presentation) {
  if (presentation == nullptr || presentation->protocol != Protocol::kHls ||
      presentation->periods.size() < 2) {
    return presentation;
  }
  const Track* first_track = nullptr;
  ExplicitSegmentIndexParameters parameters;
  for (const auto& period : presentation->periods) {
    const Track* track = HlsMediaPeriodTrack(period.get());
    if (track == nullptr) {
      return presentation;
    }
    const SegmentIndex& index = *track->segments.Index();
    if (first_track == nullptr) {
      first_track = track;
      parameters.first_sequence_number = index.FirstSequenceNumber();
      parameters.init_sections = index.InitSections();
      parameters.key_references = index.KeyReferences();
    }
    for (std::size_t i = 0; i < index.size(); ++i) {
      parameters.segments.push_back(index.At(i));
    }
  }
  if (first_track == nullptr) {
    return presentation;
  }
  const auto joined = ExplicitSegmentIndex::Create(std::move(parameters));
  if (!joined.ok()) {
    return presentation;
  }
  Track track = *first_track;
  track.id = TrackId("hls/media");
  track.segments = SegmentIndexProvider::Resolved(*joined);
  const std::shared_ptr<const Track> shared_track = Freeze(std::move(track));
  Presentation result = *presentation;
  for (auto& period : result.periods) {
    Period copy = *period;
    SwitchingSet set = *copy.switching_sets[0];
    set.tracks = {shared_track};
    copy.switching_sets[0] = Freeze(std::move(set));
    period = Freeze(std::move(copy));
  }
  return std::make_shared<const Presentation>(std::move(result));
}

}
