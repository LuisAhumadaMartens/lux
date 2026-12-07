#include "umbra/manifest/hls_live.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "penumbra/interface/http_transport.h"
#include "penumbra/interface/media_time.h"
#include "umbra/base/error_catalogue.h"
#include "umbra/base/status.h"
#include "umbra/base/task_runner.h"
#include "umbra/base/tick_clock.h"
#include "umbra/base/time_ticks.h"
#include "umbra/manifest/hls_parser.h"
#include "umbra/manifest/hls_refresh.h"
#include "umbra/manifest/ids.h"
#include "umbra/manifest/manifest_error.h"
#include "umbra/manifest/presentation.h"
#include "umbra/manifest/refresh.h"
#include "umbra/manifest/segment.h"
#include "umbra/manifest/segment_index.h"
#include "umbra/source/cmcd.h"

namespace umbra::manifest {
namespace {

using penumbra::TimeDelta;

absl::Duration ToAbslDuration(TimeDelta duration) {
  return absl::Microseconds(duration.InMicroseconds());
}

absl::Status HttpStatusError(int status) {
  const std::string message =
      absl::StrCat("HLS media playlist HTTP status ", status);
  if (status == 401 || status == 403) {
    return absl::PermissionDeniedError(message);
  }
  if (status == 404 || status == 410) {
    return absl::NotFoundError(message);
  }
  if (status == 408 || status == 504) {
    return absl::DeadlineExceededError(message);
  }
  if (status == 429 || status >= 500) {
    return absl::UnavailableError(message);
  }
  return absl::InvalidArgumentError(message);
}

std::shared_ptr<const Track> FindTrack(const Presentation& presentation,
                                       const TrackId& id) {
  for (const auto& period : presentation.periods) {
    if (period == nullptr) {
      continue;
    }
    for (const auto& set : period->switching_sets) {
      if (set == nullptr) {
        continue;
      }
      for (const auto& track : set->tracks) {
        if (track != nullptr && track->id == id) {
          return track;
        }
      }
    }
  }
  return nullptr;
}

struct MediaIndexSearch {
  const Track* track = nullptr;
  bool multiple = false;
};

MediaIndexSearch FindSingleMediaIndex(const Period& period) {
  MediaIndexSearch result;
  for (const auto& set : period.switching_sets) {
    if (set == nullptr) {
      continue;
    }
    for (const auto& track : set->tracks) {
      if (track == nullptr || !track->segments.is_resolved()) {
        continue;
      }
      const SegmentIndex* index = track->segments.Index();
      if (index == nullptr || index->empty()) {
        continue;
      }
      if (result.track != nullptr) {
        result.multiple = true;
        return result;
      }
      result.track = track.get();
    }
  }
  return result;
}

absl::StatusOr<std::shared_ptr<const SegmentIndex>> PlaylistIndex(
    const Presentation& presentation) {
  const Period* period = nullptr;
  for (const auto& candidate : presentation.periods) {
    if (candidate == nullptr) {
      continue;
    }
    if (period != nullptr) {
      return InvalidManifest(
          "runtime HLS refresh does not support discontinuity periods");
    }
    period = candidate.get();
  }
  if (period == nullptr) {
    return InvalidManifest("HLS media playlist contains no complete segments");
  }
  const MediaIndexSearch search = FindSingleMediaIndex(*period);
  if (search.multiple) {
    return InvalidManifest(
        "runtime HLS refresh requires one media segment index");
  }
  if (search.track == nullptr) {
    return InvalidManifest("HLS media playlist contains no complete segments");
  }
  return search.track->segments.SharedIndex();
}

std::optional<Segment> FirstDatedSegment(const SegmentIndex& index) {
  for (std::size_t position = 0; position < index.size(); ++position) {
    Segment segment = index.At(position);
    if (segment.program_date_time.has_value() && segment.start.is_finite()) {
      return segment;
    }
  }
  return std::nullopt;
}

std::optional<TimeDelta> OffsetFromReferences(
    const Presentation& previous, const std::vector<TrackId>& references,
    const SegmentIndex& incoming) {
  const std::optional<Segment> anchor = FirstDatedSegment(incoming);
  if (!anchor.has_value()) {
    return std::nullopt;
  }
  for (const TrackId& reference : references) {
    const std::shared_ptr<const Track> track = FindTrack(previous, reference);
    const SegmentIndex* index =
        track == nullptr ? nullptr : track->segments.Index();
    if (index == nullptr || index->empty()) {
      continue;
    }
    const std::optional<Segment> dated = FirstDatedSegment(*index);
    if (!dated.has_value()) {
      continue;
    }
    const absl::Time anchor_time =
        anchor->program_date_time.value_or(absl::InfinitePast());
    const absl::Time dated_time =
        dated->program_date_time.value_or(absl::InfinitePast());
    const absl::Duration elapsed = anchor_time - dated_time;
    return dated->start - anchor->start +
           TimeDelta::FromMicroseconds(absl::ToInt64Microseconds(elapsed));
  }
  return std::nullopt;
}

std::shared_ptr<const SegmentIndex> ShiftedIndex(
    const std::shared_ptr<const SegmentIndex>& incoming, TimeDelta offset,
    absl::Status& status) {
  ExplicitSegmentIndexParameters parameters;
  parameters.first_sequence_number = incoming->FirstSequenceNumber();
  parameters.init_sections = incoming->InitSections();
  parameters.key_references = incoming->KeyReferences();
  parameters.segments.reserve(incoming->size());
  for (std::size_t position = 0; position < incoming->size(); ++position) {
    Segment segment = incoming->At(position);
    segment.start = segment.start + offset;
    parameters.segments.push_back(std::move(segment));
  }
  auto shifted = ExplicitSegmentIndex::Create(std::move(parameters));
  if (!shifted.ok()) {
    status = shifted.status();
    return nullptr;
  }
  return {*std::move(shifted)};
}

absl::StatusOr<std::pair<std::shared_ptr<const SegmentIndex>, TimeDelta>>
AlignPlaylistIndex(const Presentation& previous, const TrackId& track_id,
                   const std::vector<TrackId>& references,
                   const std::shared_ptr<const SegmentIndex>& incoming) {
  const std::shared_ptr<const Track> track = FindTrack(previous, track_id);
  const SegmentIndex* before =
      track == nullptr ? nullptr : track->segments.Index();
  if (before == nullptr || before->empty()) {
    const std::optional<TimeDelta> offset =
        OffsetFromReferences(previous, references, *incoming);
    if (!offset.has_value() || offset->InMicroseconds() == 0) {
      return std::pair(incoming, TimeDelta::Zero());
    }
    absl::Status status = absl::OkStatus();
    auto shifted = ShiftedIndex(incoming, *offset, status);
    if (!status.ok()) {
      return status;
    }
    return std::pair(std::move(shifted), *offset);
  }
  TimeDelta offset = TimeDelta::Zero();
  const std::int64_t first =
      std::max(before->FirstSequenceNumber(), incoming->FirstSequenceNumber());
  const std::int64_t last =
      std::min(before->LastSequenceNumber(), incoming->LastSequenceNumber());
  if (first <= last) {
    const Segment old_segment = before->At(
        static_cast<std::size_t>(first - before->FirstSequenceNumber()));
    const Segment new_segment = incoming->At(
        static_cast<std::size_t>(first - incoming->FirstSequenceNumber()));
    offset = old_segment.start - new_segment.start;
  } else if (before->LastSequenceNumber() !=
                 std::numeric_limits<std::int64_t>::max() &&
             incoming->FirstSequenceNumber() ==
                 before->LastSequenceNumber() + 1) {
    offset = before->End() - incoming->Start();
  } else {
    const Segment old_segment = before->At(before->size() - 1);
    const Segment new_segment = incoming->At(0);
    if (old_segment.program_date_time.has_value() &&
        new_segment.program_date_time.has_value()) {
      const absl::Duration elapsed = *new_segment.program_date_time -
                                     (*old_segment.program_date_time +
                                      ToAbslDuration(old_segment.duration));
      const TimeDelta media_elapsed =
          TimeDelta::FromMicroseconds(absl::ToInt64Microseconds(elapsed));
      offset = before->End() + media_elapsed - incoming->Start();
    } else {
      return InvalidManifest(
          "a refreshed HLS playlist has no overlap to establish its timeline");
    }
  }
  if (offset.InMicroseconds() == 0) {
    return std::pair(incoming, offset);
  }
  absl::Status status = absl::OkStatus();
  auto shifted = ShiftedIndex(incoming, offset, status);
  if (!status.ok()) {
    return status;
  }
  return std::pair(std::move(shifted), offset);
}

std::optional<TrackId> FirstTrackId(
    const std::vector<HlsMediaPlaylistTarget>& targets) {
  if (targets.empty()) {
    return std::nullopt;
  }
  return targets.front().track;
}

bool SharesTrack(const std::vector<HlsMediaPlaylistTarget>& first,
                 const std::vector<HlsMediaPlaylistTarget>& second) {
  return std::ranges::any_of(first, [&second](const auto& target) {
    return std::ranges::any_of(second, [&target](const auto& other) {
      return target.track == other.track;
    });
  });
}

bool IsInvalidManifestStatus(const absl::Status& status) {
  const auto detail = base::GetErrorDetail(status);
  return detail.ok() && detail->has_value() &&
         detail->value().code == base::ErrorCode::kManifestInvalid;
}

struct PlaylistJobSnapshot {
  std::vector<HlsMediaPlaylistTarget> targets;
  PresentationType type = PresentationType::kDynamic;
  std::optional<LiveInfo> live;
  bool refreshed_since_conflict = true;
};

struct RefreshedPresentation {
  std::shared_ptr<const Presentation> presentation;
  bool window_pending = false;
};

struct ParsedPlaylistUpdate {
  std::shared_ptr<const Presentation> presentation;
  PresentationType type = PresentationType::kDynamic;
  std::optional<LiveInfo> live;
  bool changed = false;
  bool window_pending = false;
  std::string final_url;
};

absl::Status ReplacePlaylistTrack(
    Presentation& presentation, const HlsMediaPlaylistTarget& target,
    const std::shared_ptr<const SegmentIndex>& index,
    const std::string& final_url) {
  for (std::shared_ptr<const Period>& period : presentation.periods) {
    if (period == nullptr) {
      continue;
    }
    Period period_copy = *period;
    bool period_changed = false;
    for (std::shared_ptr<const SwitchingSet>& set :
         period_copy.switching_sets) {
      if (set == nullptr) {
        continue;
      }
      SwitchingSet set_copy = *set;
      bool set_changed = false;
      for (std::shared_ptr<const Track>& track : set_copy.tracks) {
        if (track == nullptr || track->id != target.track) {
          continue;
        }
        Track track_copy = *track;
        IndexLocation location;
        location.source = IndexLocation::Source::kHlsMediaPlaylist;
        location.uri = final_url.empty() ? target.uri : final_url;
        track_copy.segments =
            SegmentIndexProvider::Deferred(std::move(location))
                .WithIndex(index);
        track = Freeze(std::move(track_copy));
        set = Freeze(std::move(set_copy));
        period_changed = true;
        set_changed = true;
        break;
      }
      if (set_changed) {
        break;
      }
    }
    if (period_changed) {
      period = Freeze(std::move(period_copy));
      return absl::OkStatus();
    }
  }
  return absl::NotFoundError(
      "selected HLS playlist track disappeared during refresh");
}

void UpdateHlsExtension(Presentation& next, const Presentation& media_playlist,
                        const std::string& final_url) {
  if (!media_playlist.hls.has_value()) {
    return;
  }
  if (!next.hls.has_value()) {
    next.hls = HlsPresentationExtension();
  }
  if (media_playlist.hls->start_offset.has_value()) {
    next.hls->start_offset = media_playlist.hls->start_offset;
    next.hls->start_time_precise = media_playlist.hls->start_time_precise;
  }
  if (!final_url.empty()) {
    next.hls->media_playlist_uri = final_url;
  }
  for (const HlsDateRange& date_range : media_playlist.hls->date_ranges) {
    const auto existing = std::ranges::find_if(
        next.hls->date_ranges, [&date_range](const HlsDateRange& value) {
          return value.id == date_range.id;
        });
    if (existing == next.hls->date_ranges.end()) {
      next.hls->date_ranges.push_back(date_range);
    } else {
      *existing = date_range;
    }
  }
}

bool AllStatic(const std::vector<PlaylistJobSnapshot>& jobs) {
  return !jobs.empty() &&
         std::ranges::all_of(jobs, [](const PlaylistJobSnapshot& job) {
           return job.type == PresentationType::kStatic;
         });
}

penumbra::MediaTime PresentationEnd(
    const Presentation& presentation,
    const std::vector<PlaylistJobSnapshot>& jobs) {
  penumbra::MediaTime end = penumbra::MediaTime::Zero();
  for (const PlaylistJobSnapshot& job : jobs) {
    for (const HlsMediaPlaylistTarget& target : job.targets) {
      const std::shared_ptr<const Track> track =
          FindTrack(presentation, target.track);
      if (track != nullptr && track->segments.Index() != nullptr &&
          !track->segments.Index()->empty()) {
        end = std::max(end, track->segments.Index()->End());
      }
    }
  }
  return end;
}

std::optional<LiveInfo> LatestLiveInfo(
    const std::vector<PlaylistJobSnapshot>& jobs) {
  std::optional<LiveInfo> live;
  for (const PlaylistJobSnapshot& job : jobs) {
    if (job.live.has_value()) {
      live = job.live;
    }
  }
  return live;
}

bool AllRefreshedSinceConflict(const std::vector<PlaylistJobSnapshot>& jobs) {
  return std::ranges::all_of(jobs, [](const PlaylistJobSnapshot& job) {
    return job.refreshed_since_conflict;
  });
}

bool UsableWindow(const LiveInfo& live) {
  return live.window_start.is_finite() && live.window_end.is_finite() &&
         live.window_end > live.window_start;
}

bool IntersectLiveWindows(LiveInfo& live, const Presentation& presentation,
                          const std::vector<PlaylistJobSnapshot>& jobs) {
  bool found_index = false;
  for (const PlaylistJobSnapshot& job : jobs) {
    for (const HlsMediaPlaylistTarget& target : job.targets) {
      const std::shared_ptr<const Track> track =
          FindTrack(presentation, target.track);
      if (track == nullptr || track->segments.Index() == nullptr ||
          track->segments.Index()->empty()) {
        continue;
      }
      const SegmentIndex* index = track->segments.Index();
      if (!index->Start().is_finite() || !index->End().is_finite()) {
        continue;
      }
      if (!live.window_start.is_finite() ||
          index->Start() > live.window_start) {
        live.window_start = index->Start();
      }
      if (!live.window_end.is_finite() || index->End() < live.window_end) {
        live.window_end = index->End();
      }
      found_index = true;
    }
  }
  return found_index;
}

absl::StatusOr<bool> UpdateLiveWindow(
    LiveInfo& live, const Presentation& presentation,
    const std::vector<PlaylistJobSnapshot>& jobs,
    const std::optional<LiveInfo>& previous_live, bool conflict_open) {
  if (!IntersectLiveWindows(live, presentation, jobs) ||
      live.window_end > live.window_start) {
    return false;
  }
  if (!previous_live.has_value() || !UsableWindow(*previous_live) ||
      (conflict_open && AllRefreshedSinceConflict(jobs))) {
    return InvalidManifest(
        "selected HLS media playlists have no common live window");
  }
  live.window_start = previous_live->window_start;
  live.window_end = previous_live->window_end;
  return true;
}

void CloseLastPeriod(Presentation& presentation, penumbra::MediaTime end) {
  if (presentation.periods.empty() || presentation.periods.back() == nullptr) {
    return;
  }
  const Period& last = *presentation.periods.back();
  if (!last.duration.is_unknown() || !last.start.is_finite() ||
      end <= last.start) {
    return;
  }
  Period closed = last;
  closed.duration = end - last.start;
  presentation.periods.back() = Freeze(std::move(closed));
}

absl::StatusOr<RefreshedPresentation> BuildRefreshedPresentation(
    const std::shared_ptr<const Presentation>& previous,
    const std::vector<PlaylistJobSnapshot>& jobs,
    const std::vector<HlsMediaPlaylistTarget>& current_targets,
    const Presentation& media_playlist,
    const std::shared_ptr<const SegmentIndex>& index,
    const std::string& final_url, bool conflict_open) {
  Presentation next = *previous;
  bool window_pending = false;
  for (const HlsMediaPlaylistTarget& target : current_targets) {
    absl::Status status = ReplacePlaylistTrack(next, target, index, final_url);
    if (!status.ok()) {
      return status;
    }
  }
  UpdateHlsExtension(next, media_playlist, final_url);
  if (AllStatic(jobs)) {
    next.type = PresentationType::kStatic;
    next.live.reset();
    const penumbra::MediaTime end = PresentationEnd(next, jobs);
    if (end.is_finite()) {
      next.duration =
          penumbra::TimeDelta::FromMicroseconds(end.InMicroseconds());
      CloseLastPeriod(next, end);
    }
  } else {
    next.type = PresentationType::kDynamic;
    std::optional<LiveInfo> live = LatestLiveInfo(jobs);
    if (live.has_value()) {
      auto pending =
          UpdateLiveWindow(*live, next, jobs, previous->live, conflict_open);
      if (!pending.ok()) {
        return pending.status();
      }
      window_pending = *pending;
      next.live = live;
    }
  }
  auto refreshed = RefreshPresentation(previous, std::move(next));
  if (!refreshed.ok()) {
    return refreshed.status();
  }
  return RefreshedPresentation{.presentation = *std::move(refreshed),
                               .window_pending = window_pending};
}

}

class HlsMediaPlaylistRefresher::Impl final
    : public std::enable_shared_from_this<HlsMediaPlaylistRefresher::Impl> {
 public:
  class Receiver final : public penumbra::HttpTransportCallbacks {
   public:
    Receiver(std::weak_ptr<Impl> owner, std::uint64_t generation,
             std::string requested_url, std::size_t max_bytes, bool strict,
             std::shared_ptr<const Presentation> previous,
             std::vector<PlaylistJobSnapshot> jobs,
             std::vector<HlsMediaPlaylistTarget> targets, bool conflict_open,
             std::string wire_url, std::string injected_cmcd,
             std::shared_ptr<std::atomic_bool> active)
        : owner_(std::move(owner)),
          generation_(generation),
          requested_url_(std::move(requested_url)),
          wire_url_(std::move(wire_url)),
          injected_cmcd_(std::move(injected_cmcd)),
          max_bytes_(max_bytes),
          strict_(strict),
          previous_(std::move(previous)),
          jobs_(std::move(jobs)),
          targets_(std::move(targets)),
          conflict_open_(conflict_open),
          active_(std::move(active)) {}

    absl::Status OnResponse(penumbra::HttpResponseHead head) override {
      if (!active_->load()) {
        return absl::OkStatus();
      }
      if (head.status < 200 || head.status >= 300) {
        rejected_ = true;
        PostFailure(HttpStatusError(head.status), head.status,
                    std::move(head.headers));
        return absl::OkStatus();
      }
      response_url_ = std::move(head.final_url);
      return absl::OkStatus();
    }

    absl::Status OnChunk(penumbra::HttpChunk chunk) override {
      if (rejected_ || !active_->load()) {
        return absl::OkStatus();
      }
      if (chunk.data.size() > max_bytes_ - std::min(max_bytes_, body_.size())) {
        rejected_ = true;
        PostFailure(InvalidManifest(
            "refreshed HLS media playlist exceeds configured byte limit"));
        return absl::OkStatus();
      }
      body_.insert(body_.end(), chunk.data.span().begin(),
                   chunk.data.span().end());
      return absl::OkStatus();
    }

    absl::Status OnComplete(penumbra::HttpMetrics metrics) override {
      if (rejected_ || !active_->load()) {
        return absl::OkStatus();
      }
      std::string final_url = std::move(response_url_);
      if (final_url.empty()) {
        final_url = metrics.final_url.empty() ? requested_url_
                                              : std::move(metrics.final_url);
      }
      if (!injected_cmcd_.empty() && final_url == wire_url_) {
        final_url = requested_url_;
      } else if (!injected_cmcd_.empty()) {
        auto logical = source::RemoveInjectedCmcdQuery(std::move(final_url),
                                                       injected_cmcd_);
        if (!logical.ok()) {
          PostFailure(logical.status());
          return absl::OkStatus();
        }
        final_url = *std::move(logical);
      }
      const std::string text(body_.begin(), body_.end());
      HlsParserOptions options;
      options.base_uri = final_url;
      options.strict = strict_;
      if (previous_->hls.has_value()) {
        options.imported_variables = previous_->hls->variables;
      }
      auto parsed = ParseHlsPlaylist(text, options);
      if (!parsed.ok()) {
        PostFailure(parsed.status());
        return absl::OkStatus();
      }
      if (jobs_.empty()) {
        PostFailure(absl::FailedPreconditionError(
            "HLS playlist refresh has no selected tracks"));
        return absl::OkStatus();
      }
      jobs_.back().type = parsed->type;
      jobs_.back().live = parsed->live;
      const auto identity = FirstTrackId(targets_);
      if (!identity.has_value()) {
        PostFailure(absl::FailedPreconditionError(
            "HLS playlist refresh has no track identity"));
        return absl::OkStatus();
      }
      auto index = PlaylistIndex(*parsed);
      if (!index.ok()) {
        PostFailure(index.status());
        return absl::OkStatus();
      }
      std::vector<TrackId> references;
      for (std::size_t job = 0; job + 1 < jobs_.size(); ++job) {
        for (const HlsMediaPlaylistTarget& other : jobs_[job].targets) {
          references.push_back(other.track);
        }
      }
      auto aligned =
          AlignPlaylistIndex(*previous_, *identity, references, *index);
      if (!aligned.ok()) {
        PostFailure(aligned.status());
        return absl::OkStatus();
      }
      Presentation media_playlist = *parsed;
      if (media_playlist.live.has_value()) {
        media_playlist.live->window_start =
            media_playlist.live->window_start + aligned->second;
        media_playlist.live->window_end =
            media_playlist.live->window_end + aligned->second;
      }
      jobs_.back().live = media_playlist.live;
      const std::shared_ptr<const Track> before =
          FindTrack(*previous_, *identity);
      const SegmentIndex* before_index =
          before == nullptr ? nullptr : before->segments.Index();
      const bool changed =
          before_index == nullptr || !before_index->Equals(*aligned->first);
      auto refreshed =
          BuildRefreshedPresentation(previous_, jobs_, targets_, media_playlist,
                                     aligned->first, final_url, conflict_open_);
      if (!refreshed.ok()) {
        PostFailure(refreshed.status());
        return absl::OkStatus();
      }
      PostResult(ParsedPlaylistUpdate{
          .presentation = std::move(refreshed->presentation),
          .type = media_playlist.type,
          .live = media_playlist.live,
          .changed = changed,
          .window_pending = refreshed->window_pending,
          .final_url = std::move(final_url)});
      return absl::OkStatus();
    }

    absl::Status OnError(absl::Status error) override {
      if (!rejected_ && active_->load()) {
        rejected_ = true;
        PostFailure(std::move(error));
      }
      return absl::OkStatus();
    }

   private:
    void PostFailure(absl::Status error, int http_status = 0,
                     std::vector<penumbra::HttpHeader> headers = {}) {
      if (const std::shared_ptr<Impl> owner = owner_.lock()) {
        const std::uint64_t generation = generation_;
        owner->PostCallback([owner, generation, error = std::move(error),
                             http_status,
                             headers = std::move(headers)]() mutable {
          owner->RequestFailed(generation, std::move(error), http_status,
                               std::move(headers));
        });
      }
    }

    void PostResult(ParsedPlaylistUpdate result) {
      if (const std::shared_ptr<Impl> owner = owner_.lock()) {
        const std::uint64_t generation = generation_;
        owner->PostCallback(
            [owner, generation, result = std::move(result)]() mutable {
              owner->RequestCompleted(generation, std::move(result));
            });
      }
    }

    std::weak_ptr<Impl> owner_;
    std::uint64_t generation_ = 0;
    std::string requested_url_;
    std::string response_url_;
    std::string wire_url_;
    std::string injected_cmcd_;
    std::size_t max_bytes_ = 0;
    bool strict_ = false;
    bool rejected_ = false;
    std::vector<std::uint8_t> body_;
    std::shared_ptr<const Presentation> previous_;
    std::vector<PlaylistJobSnapshot> jobs_;
    std::vector<HlsMediaPlaylistTarget> targets_;
    bool conflict_open_ = false;
    std::shared_ptr<std::atomic_bool> active_;
  };

  struct Job {
    std::string uri;
    std::vector<HlsMediaPlaylistTarget> targets;
    HlsPlaylistReloadPolicy policy;
    base::TimeTicks due;
    std::optional<LiveInfo> live;
    PresentationType type = PresentationType::kDynamic;
    bool has_response = false;
    bool ended = false;
    std::uint64_t response_serial = 0;
  };

  explicit Impl(HlsMediaPlaylistRefresherConfig config)
      : config_(std::move(config)),
        presentation_(config_.presentation),
        clock_(config_.clock == nullptr ? &base::GetDefaultTickClock()
                                        : config_.clock) {
    SetJobs(config_.targets);
  }

  ~Impl() {
    if (request_active_ != nullptr) {
      request_active_->store(false);
    }
    if (handle_ != nullptr) {
      handle_->Cancel();
    }
  }

  Impl(const Impl&) = delete;
  Impl& operator=(const Impl&) = delete;

  void Start() {
    if (stopped_ || started_) {
      return;
    }
    started_ = true;
    for (Job& job : jobs_) {
      job.due = clock_->NowTicks();
    }
    Schedule();
  }

  void UpdateSelection(std::shared_ptr<const Presentation> presentation,
                       std::vector<HlsMediaPlaylistTarget> targets) {
    if (stopped_ || presentation == nullptr) {
      return;
    }
    const bool changed =
        targets != config_.targets || presentation != presentation_;
    config_.targets = std::move(targets);
    presentation_ = std::move(presentation);
    if (!changed) {
      return;
    }
    ++generation_;
    if (request_active_ != nullptr) {
      request_active_->store(false);
      request_active_.reset();
    }
    if (handle_ != nullptr) {
      handle_->Cancel();
      handle_.reset();
    }
    active_job_.reset();
    SetJobs(config_.targets);
    if (started_) {
      for (Job& job : jobs_) {
        if (!job.has_response) {
          job.due = clock_->NowTicks();
        }
      }
      Schedule();
    }
  }

  void Stop() {
    stopped_ = true;
    ++generation_;
    if (request_active_ != nullptr) {
      request_active_->store(false);
      request_active_.reset();
    }
    if (handle_ != nullptr) {
      handle_->Cancel();
      handle_.reset();
    }
    active_job_.reset();
  }

  void DeferRetry(const std::string& uri, absl::Duration delay) {
    for (Job& job : jobs_) {
      if (job.uri == uri) {
        job.due = clock_->NowTicks() + std::max(delay, absl::ZeroDuration());
      }
    }
  }

  bool Post(std::function<void()> task) const {
    if (config_.runner->RunsTasksInCurrentSequence()) {
      task();
      return true;
    }
    return config_.runner->PostTask(std::move(task));
  }

  bool PostCallback(std::function<void()> task) const {
    return config_.runner->PostTask(std::move(task));
  }

 private:
  void SetJobs(const std::vector<HlsMediaPlaylistTarget>& targets) {
    std::vector<Job> next;
    for (const HlsMediaPlaylistTarget& target : targets) {
      if (target.uri.empty()) {
        continue;
      }
      auto found = std::ranges::find_if(
          next, [&target](const Job& job) { return job.uri == target.uri; });
      if (found == next.end()) {
        Job job;
        job.uri = target.uri;
        const auto old =
            std::ranges::find_if(jobs_, [&target](const Job& candidate) {
              return candidate.uri == target.uri &&
                     SharesTrack(candidate.targets, {target});
            });
        if (old != jobs_.end()) {
          job.policy = old->policy;
          job.due = old->due;
          job.live = old->live;
          job.type = old->type;
          job.has_response = old->has_response;
          job.ended = old->ended;
          job.response_serial = old->response_serial;
        }
        next.push_back(std::move(job));
        found = std::prev(next.end());
      }
      const auto old_target =
          std::ranges::find_if(jobs_, [&target](const Job& job) {
            return job.uri == target.uri && SharesTrack(job.targets, {target});
          });
      if (old_target == jobs_.end()) {
        found->has_response = false;
        found->ended = false;
        found->type = PresentationType::kDynamic;
        found->live.reset();
      }
      if (std::ranges::find(found->targets, target) == found->targets.end()) {
        found->targets.push_back(target);
      }
    }
    jobs_ = std::move(next);
  }

  void Schedule() {
    if (stopped_ || !started_ || dispatching_failure_ ||
        active_job_.has_value() || jobs_.empty()) {
      return;
    }
    std::optional<std::size_t> next;
    for (std::size_t index = 0; index < jobs_.size(); ++index) {
      if (jobs_[index].ended) {
        continue;
      }
      if (!next.has_value() || jobs_[index].due < jobs_[*next].due) {
        next = index;
      }
    }
    if (!next.has_value()) {
      return;
    }
    const base::TimeTicks now = clock_->NowTicks();
    if (jobs_[*next].due > now) {
      const std::uint64_t schedule_generation = generation_;
      const absl::Duration delay = jobs_[*next].due - now;
      const std::weak_ptr<Impl> weak = weak_from_this();
      config_.runner->PostDelayedTask(
          [weak, schedule_generation] {
            if (const std::shared_ptr<Impl> owner = weak.lock();
                owner != nullptr && owner->generation_ == schedule_generation) {
              owner->Schedule();
            }
          },
          delay);
      return;
    }
    StartRequest(*next);
  }

  absl::Status AddCmcd(penumbra::HttpRequest& request,
                       std::string& injected_cmcd) const {
    if (!config_.cmcd.has_value()) {
      return absl::OkStatus();
    }
    source::CmcdData data;
    data.object_type = source::CmcdObjectType::kManifest;
    data.streaming_format = source::CmcdStreamingFormat::kHls;
    data.session_id = config_.cmcd->session_id;
    if (!config_.cmcd->content_id.empty()) {
      data.content_id = config_.cmcd->content_id;
    }
    data.stream_type = source::CmcdStreamType::kLive;
    if (config_.cmcd->query) {
      auto query = source::SerializeCmcdQuery(data);
      if (!query.ok()) {
        return query.status();
      }
      if (absl::Status status = source::AddCmcdQuery(request.url, *query);
          !status.ok()) {
        return status;
      }
      injected_cmcd = *std::move(query);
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

  void StartRequest(std::size_t index) {
    if (stopped_ || index >= jobs_.size()) {
      return;
    }
    active_job_ = index;
    const std::uint64_t request_generation = ++generation_;
    request_active_ = std::make_shared<std::atomic_bool>(true);
    penumbra::HttpRequest request;
    request.method = penumbra::HttpMethod::kGet;
    request.url = jobs_[index].uri;
    request.request_class = penumbra::RequestClass::kManifest;
    request.priority = penumbra::RequestPriority::kHigh;
    request.include_credentials = config_.include_credentials;
    const std::string logical_url = request.url;
    std::string injected_cmcd;
    if (absl::Status cmcd_status = AddCmcd(request, injected_cmcd);
        !cmcd_status.ok()) {
      RequestFailed(request_generation, std::move(cmcd_status), 0, {});
      return;
    }
    std::vector<PlaylistJobSnapshot> snapshots;
    snapshots.reserve(jobs_.size());
    for (std::size_t job_index = 0; job_index < jobs_.size(); ++job_index) {
      if (job_index == index) {
        continue;
      }
      snapshots.push_back(
          {.targets = jobs_[job_index].targets,
           .type = jobs_[job_index].type,
           .live = jobs_[job_index].live,
           .refreshed_since_conflict =
               conflict_open_ &&
               jobs_[job_index].response_serial >= conflict_serial_});
    }
    snapshots.push_back({.targets = jobs_[index].targets,
                         .type = jobs_[index].type,
                         .live = jobs_[index].live,
                         .refreshed_since_conflict = true});
    auto receiver = std::make_shared<Receiver>(
        weak_from_this(), request_generation, logical_url,
        config_.max_playlist_bytes, config_.strict, presentation_,
        std::move(snapshots), jobs_[index].targets, conflict_open_, request.url,
        std::move(injected_cmcd), request_active_);
    auto started = config_.transport->Start(std::move(request), receiver);
    if (!started.ok()) {
      RequestFailed(request_generation, started.status(), 0, {});
      return;
    }
    handle_ = std::move(*started);
  }

  void RequestFailed(std::uint64_t request_generation, absl::Status status,
                     int http_status,
                     std::vector<penumbra::HttpHeader> headers) {
    if (stopped_ || request_generation != generation_ ||
        !active_job_.has_value()) {
      return;
    }
    const std::size_t index = *active_job_;
    handle_.reset();
    if (request_active_ != nullptr) {
      request_active_->store(false);
      request_active_.reset();
    }
    active_job_.reset();
    const bool fatal = IsInvalidManifestStatus(status);
    const Job& job = jobs_[index];
    jobs_[index].due = clock_->NowTicks() + absl::Seconds(1);
    dispatching_failure_ = true;
    config_.on_update(
        HlsMediaPlaylistRefreshUpdate{.presentation = presentation_,
                                      .targets = job.targets,
                                      .stale_targets = {},
                                      .initial = !initial_update_delivered_,
                                      .status = std::move(status),
                                      .http_status = http_status,
                                      .playlist_uri = job.uri,
                                      .response_headers = std::move(headers)});
    dispatching_failure_ = false;
    if (fatal) {
      Stop();
    } else {
      Schedule();
    }
  }

  void RequestCompleted(std::uint64_t request_generation,
                        ParsedPlaylistUpdate parsed) {
    if (stopped_ || request_generation != generation_ ||
        !active_job_.has_value()) {
      return;
    }
    const std::size_t index = *active_job_;
    handle_.reset();
    if (request_active_ != nullptr) {
      request_active_->store(false);
      request_active_.reset();
    }
    const std::vector<HlsMediaPlaylistTarget> job_targets =
        jobs_[index].targets;
    const std::optional<TrackId> identity = FirstTrackId(job_targets);
    if (!identity.has_value()) {
      jobs_[index].ended = true;
      active_job_.reset();
      Schedule();
      return;
    }
    jobs_[index].has_response = true;
    jobs_[index].response_serial = ++response_serial_;
    if (!parsed.window_pending) {
      conflict_open_ = false;
    } else if (!conflict_open_) {
      conflict_open_ = true;
      conflict_serial_ = jobs_[index].response_serial;
    }
    jobs_[index].type = parsed.type;
    jobs_[index].live = parsed.live;
    active_job_.reset();
    presentation_ = std::move(parsed.presentation);
    jobs_[index].uri = std::move(parsed.final_url);
    if (jobs_[index].type == PresentationType::kStatic) {
      jobs_[index].ended = true;
    }
    HlsReloadDecision decision;
    if (!jobs_[index].ended &&
        presentation_->type == PresentationType::kDynamic) {
      decision = jobs_[index].policy.OnResponse(
          *presentation_, *identity, parsed.changed, clock_->NowTicks(),
          config_.stale_playlist_failover);
    }
    if (jobs_[index].ended) {
      jobs_[index].due = clock_->NowTicks();
    } else if (!decision.reload) {
      jobs_[index].due = clock_->NowTicks() + absl::Seconds(1);
    } else {
      jobs_[index].due = clock_->NowTicks() + decision.delay;
    }
    std::vector<HlsMediaPlaylistTarget> stale_targets;
    if (decision.failover) {
      stale_targets = jobs_[index].targets;
    }
    const bool initial = !initial_update_delivered_;
    initial_update_delivered_ = true;
    const std::uint64_t completed_generation = generation_;
    config_.on_update(
        HlsMediaPlaylistRefreshUpdate{.presentation = presentation_,
                                      .targets = job_targets,
                                      .stale_targets = std::move(stale_targets),
                                      .initial = initial,
                                      .status = absl::OkStatus(),
                                      .http_status = 0,
                                      .playlist_uri = jobs_[index].uri,
                                      .response_headers = {}});
    if (generation_ == completed_generation) {
      Schedule();
    }
  }

  HlsMediaPlaylistRefresherConfig config_;
  std::shared_ptr<const Presentation> presentation_;
  std::vector<Job> jobs_;
  const base::TickClock* clock_;
  std::unique_ptr<penumbra::HttpRequestHandle> handle_;
  std::shared_ptr<std::atomic_bool> request_active_;
  std::optional<std::size_t> active_job_;
  std::uint64_t generation_ = 0;
  std::uint64_t response_serial_ = 0;
  std::uint64_t conflict_serial_ = 0;
  bool conflict_open_ = false;
  bool started_ = false;
  bool stopped_ = false;
  bool initial_update_delivered_ = false;
  bool dispatching_failure_ = false;
};

absl::StatusOr<std::unique_ptr<HlsMediaPlaylistRefresher>>
HlsMediaPlaylistRefresher::Create(HlsMediaPlaylistRefresherConfig config) {
  if (config.presentation == nullptr ||
      config.presentation->protocol != Protocol::kHls ||
      config.transport == nullptr || config.runner == nullptr ||
      config.on_update == nullptr || config.max_playlist_bytes == 0) {
    return absl::InvalidArgumentError(
        "invalid HLS media playlist refresher configuration");
  }
  auto impl = std::make_shared<Impl>(std::move(config));
  return std::unique_ptr<HlsMediaPlaylistRefresher>(
      new HlsMediaPlaylistRefresher(std::move(impl)));
}

HlsMediaPlaylistRefresher::HlsMediaPlaylistRefresher(std::shared_ptr<Impl> impl)
    : impl_(std::move(impl)) {}

HlsMediaPlaylistRefresher::~HlsMediaPlaylistRefresher() { Stop(); }

void HlsMediaPlaylistRefresher::Start() {
  if (impl_ != nullptr) {
    const std::shared_ptr<Impl> impl = impl_;
    impl->Post([impl] { impl->Start(); });
  }
}

void HlsMediaPlaylistRefresher::UpdateSelection(
    std::shared_ptr<const Presentation> presentation,
    std::vector<HlsMediaPlaylistTarget> targets) {
  if (impl_ != nullptr) {
    const std::shared_ptr<Impl> impl = impl_;
    impl->Post([impl, presentation = std::move(presentation),
                targets = std::move(targets)]() mutable {
      impl->UpdateSelection(std::move(presentation), std::move(targets));
    });
  }
}

void HlsMediaPlaylistRefresher::DeferRetry(const std::string& playlist_uri,
                                           absl::Duration delay) {
  if (impl_ != nullptr) {
    const std::shared_ptr<Impl> impl = impl_;
    impl->Post(
        [impl, playlist_uri, delay] { impl->DeferRetry(playlist_uri, delay); });
  }
}

void HlsMediaPlaylistRefresher::Stop() {
  if (impl_ != nullptr) {
    const std::shared_ptr<Impl> impl = std::move(impl_);
    impl->Post([impl] { impl->Stop(); });
  }
}

}
