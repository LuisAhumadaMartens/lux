#include "penumbra/web/mse/mse_player.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "penumbra/interface/callback_dispatcher.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/decoder_types.h"
#include "penumbra/interface/drop_attribution.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/interface.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/shared_bytes.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/interface/task_runner.h"
#include "penumbra/web/mse/fragment_muxer.h"
#include "penumbra/web/mse/media_source_driver.h"

namespace penumbra::web {
namespace {

enum class Presentation : uint8_t {
  kPending,
  kReady,
  kPresenting,
  kStarved,
  kEnded
};

struct Segment {
  SharedBytes bytes;
  MediaTime start = MediaTime::Unknown();
  MediaTime end = MediaTime::Unknown();
  std::vector<MediaTime> random_access_points;
  std::optional<MediaTime> trim_from;
  bool media = false;
  bool discarded = false;
};

struct Operation {
  uint64_t id = 0;
  bool append = false;
  Segment segment;
};

struct Track {
  uint32_t id = 0;
  StreamType type = StreamType::kVideo;
  size_t max_samples = 0;
  std::unique_ptr<FragmentMuxer> muxer;
  bool needs_initialization = true;
  bool granted = false;
  bool input_closed = false;
  bool quota_hold = false;
  bool quota_reported = false;
  bool removing = false;
  bool appended = false;
  std::deque<Operation> operations;
  std::deque<Segment> held;
  std::vector<BufferedRange> buffered;
  std::vector<MediaTime> random_access_points;
  MediaTime settled_end = MediaTime::Unknown();
};

struct PreparedRun {
  std::unique_ptr<FragmentMuxer> muxer;
  bool change_type = false;
  std::optional<Segment> initialization;
  Segment media;
};

bool Contains(const BufferedRange& range, MediaTime position) {
  return range.start <= position && position < range.end;
}

class Core final : public MediaSourceClient,
                   public std::enable_shared_from_this<Core> {
 public:
  Core(SeekTicket ticket, const DecoderSettings& decoder,
       std::shared_ptr<PlayerCallbacks> callbacks,
       MsePlayerDependencies dependencies, std::vector<Track> tracks)
      : ticket_(ticket),
        drops_(decoder.dropped_frames_max_percent,
               TimeDelta::FromMilliseconds(decoder.dropped_frames_window_ms)),
        callbacks_(std::move(callbacks)),
        driver_(std::move(dependencies.driver)),
        muxers_(std::move(dependencies.muxers)),
        control_(std::move(dependencies.control)),
        now_(std::move(dependencies.now)),
        options_(dependencies.options),
        tracks_(std::move(tracks)),
        has_video_(std::ranges::any_of(tracks_,
                                       [](const Track& track) {
                                         return track.type ==
                                                StreamType::kVideo;
                                       })),
        anchor_at_(now_()) {}

  absl::Status Open(const PlayerConfig& config) {
    OpenRequest request;
    request.epoch = ticket_;
    request.timestamp_offset = TimeDelta::Zero() - options_.decode_bias;
    for (const Track& track : tracks_) {
      request.buffers.push_back(
          {.track_id = track.id, .mime_type = track.muxer->MimeType()});
    }
    driver_->Open(std::move(request), this);
    UpdateTimeline(config.timeline);
    driver_->SetPreservesPitch(config.preserves_pitch);
    driver_->SetPlaybackRate(0.0);
    ScheduleService();
    if (failed_) {
      Stop().IgnoreError();
      return absl::UnavailableError("the control sequence rejected a task");
    }
    return absl::OkStatus();
  }

  absl::Status WriteSamples(SeekTicket ticket, uint32_t track_id,
                            std::span<const EncodedSample> samples) {
    if (absl::Status status = CheckTicket(ticket); !status.ok()) {
      return status;
    }
    if (ticket < ticket_) {
      return absl::OkStatus();
    }
    Track* track = Find(track_id);
    if (track == nullptr) {
      return absl::InvalidArgumentError("unknown track");
    }
    if (samples.empty() || samples.size() > track->max_samples) {
      return absl::InvalidArgumentError("sample count is outside the grant");
    }
    for (const EncodedSample& sample : samples) {
      if (sample.track_id != track_id) {
        return absl::InvalidArgumentError("sample belongs to another track");
      }
      if (sample.config_change != nullptr &&
          sample.config_change->type() != track->type) {
        return absl::InvalidArgumentError(
            "configuration change alters the stream type");
      }
      if (sample.encryption.has_value()) {
        return absl::UnimplementedError(
            "encrypted samples need the media key path");
      }
    }
    if (!track->granted) {
      return absl::FailedPreconditionError("no outstanding grant");
    }
    if (failed_) {
      track->granted = false;
      return absl::OkStatus();
    }
    auto prepared = Prepare(*track, samples);
    if (!prepared.ok()) {
      return prepared.status();
    }
    track->granted = false;
    for (PreparedRun& run : *prepared) {
      if (run.muxer != nullptr) {
        if (run.change_type) {
          driver_->ChangeType(track->id, run.muxer->MimeType());
        }
        track->muxer = std::move(run.muxer);
      }
      if (run.initialization.has_value()) {
        Submit(*track, std::move(*run.initialization));
      }
      Submit(*track, std::move(run.media));
    }
    track->needs_initialization = false;
    ScheduleService();
    return absl::OkStatus();
  }

  absl::Status EndOfStream(SeekTicket ticket, uint32_t track_id) {
    if (absl::Status status = CheckTicket(ticket); !status.ok()) {
      return status;
    }
    if (ticket < ticket_) {
      return absl::OkStatus();
    }
    Track* track = Find(track_id);
    if (track == nullptr) {
      return absl::InvalidArgumentError("unknown track");
    }
    if (!track->granted) {
      return absl::FailedPreconditionError("no outstanding grant");
    }
    track->granted = false;
    track->input_closed = true;
    ScheduleService();
    return absl::OkStatus();
  }

  absl::Status TruncateTrack(SeekTicket ticket, uint32_t track_id,
                             MediaTime from) {
    if (stopped_) {
      return absl::FailedPreconditionError("player is stopped");
    }
    if (ticket < ticket_) {
      return absl::OkStatus();
    }
    Track* track = Find(track_id);
    if (ticket > ticket_ || track == nullptr || !from.is_finite()) {
      return absl::InvalidArgumentError("unknown track, ticket or position");
    }
    if (from < EstimatedTime() + options_.truncation_guard) {
      return absl::OutOfRangeError("truncation inside the guard");
    }
    if (presentation_ == Presentation::kEnded) {
      return absl::FailedPreconditionError("track has reported its end");
    }
    if (failed_) {
      return absl::OkStatus();
    }
    Truncate(*track, from);
    ScheduleService();
    return absl::OkStatus();
  }

  absl::Status Seek(SeekTicket ticket, MediaTime position) {
    if (stopped_) {
      return absl::FailedPreconditionError("player is stopped");
    }
    if (ticket <= ticket_) {
      return absl::InvalidArgumentError("seek ticket must increase");
    }
    if (!position.is_finite()) {
      return absl::InvalidArgumentError("seek position must be finite");
    }
    StartGeneration(ticket, position);
    seek_target_ = position;
    driver_->Reset(ticket, position);
    ScheduleService();
    return absl::OkStatus();
  }

  absl::Status Flush(SeekTicket ticket) {
    if (stopped_) {
      return absl::FailedPreconditionError("player is stopped");
    }
    if (ticket <= ticket_) {
      return absl::InvalidArgumentError("flush ticket must increase");
    }
    StartGeneration(ticket, EstimatedTime());
    driver_->Reset(ticket, std::nullopt);
    ScheduleService();
    return absl::OkStatus();
  }

  absl::Status SetPlaybackRate(double rate) {
    if (stopped_) {
      return absl::FailedPreconditionError("player is stopped");
    }
    if (!std::isfinite(rate) || rate < 0.0) {
      return absl::InvalidArgumentError("invalid playback rate");
    }
    anchor_media_ = EstimatedTime();
    anchor_at_ = now_();
    rate_ = rate;
    drops_restart_ = true;
    driver_->SetPlaybackRate(rate);
    return absl::OkStatus();
  }

  absl::Status SetTimeline(const Timeline& timeline) {
    if (stopped_) {
      return absl::FailedPreconditionError("player is stopped");
    }
    UpdateTimeline(timeline);
    return absl::OkStatus();
  }

  absl::Status SetPreservesPitch(bool preserves_pitch) {
    if (stopped_) {
      return absl::FailedPreconditionError("player is stopped");
    }
    driver_->SetPreservesPitch(preserves_pitch);
    return absl::OkStatus();
  }

  absl::Status SetVolume(double volume) {
    if (stopped_) {
      return absl::FailedPreconditionError("player is stopped");
    }
    if (!std::isfinite(volume) || volume < 0.0 || volume > 1.0) {
      return absl::InvalidArgumentError("volume is outside [0, 1]");
    }
    driver_->SetVolume(volume);
    return absl::OkStatus();
  }

  absl::Status SetBounds(uint32_t track_id, OutputBounds bounds) const {
    if (stopped_) {
      return absl::FailedPreconditionError("player is stopped");
    }
    const Track* track = Find(track_id);
    if (track == nullptr || track->type != StreamType::kVideo) {
      return absl::InvalidArgumentError("bounds need a video track");
    }
    if (bounds.width < 0 || bounds.height < 0) {
      return absl::InvalidArgumentError("bounds extent is negative");
    }
    return absl::OkStatus();
  }

  [[nodiscard]] absl::StatusOr<PlaybackSnapshot> GetSnapshot() const {
    if (stopped_) {
      return absl::FailedPreconditionError("player is stopped");
    }
    PlaybackSnapshot snapshot;
    snapshot.media_time = EstimatedTime();
    const uint64_t total = Since(frames_.total, baseline_.total);
    const uint64_t dropped = Since(frames_.dropped, baseline_.dropped);
    snapshot.frames.dropped = dropped;
    snapshot.frames.decoded = total > dropped ? total - dropped : 0;
    snapshot.frames.corrupted = Since(frames_.corrupted, baseline_.corrupted);
    snapshot.output = {.display_width = display_width_,
                       .display_height = display_height_,
                       .overload_height = overload_height_};
    return snapshot;
  }

  absl::Status Stop() {
    if (stopped_) {
      return absl::OkStatus();
    }
    stopped_ = true;
    driver_->Close();
    callbacks_.reset();
    for (Track& track : tracks_) {
      track.operations.clear();
      track.held.clear();
    }
    return absl::OkStatus();
  }

  void OnOperation(OperationResult result) override {
    if (stopped_) {
      return;
    }
    Track* track = Find(result.track_id);
    if (track == nullptr || track->operations.empty() ||
        track->operations.front().id != result.operation) {
      return;
    }
    Operation operation = std::move(track->operations.front());
    track->operations.pop_front();
    if (result.outcome == OperationOutcome::kDone ||
        result.outcome == OperationOutcome::kQuotaExceeded) {
      track->buffered = std::move(result.buffered);
    }
    if (!operation.append) {
      track->removing = false;
      PruneRandomAccessPoints(*track);
      if (result.outcome == OperationOutcome::kFailed) {
        Fail(absl::DataLossError("the source buffer rejected a removal"),
             PortErrorCategory::kOutput, RecoveryHint::kRecreate);
      } else if (track->quota_hold && track->operations.empty()) {
        Resubmit(*track);
      }
    } else {
      SettleAppend(*track, std::move(operation.segment), result.outcome);
    }
    if (failed_) {
      return;
    }
    RelieveQuota(*track);
    Evict(*track);
    FinishInput();
    const bool nudged = CloseGap();
    if (!EvaluateEnd()) {
      EvaluatePresentation(nudged);
    }
    GrantEligible();
  }

  void OnElement(const ElementSnapshot& snapshot) override {
    if (stopped_) {
      return;
    }
    frames_.total = std::max(frames_.total, snapshot.total_video_frames);
    frames_.dropped = std::max(frames_.dropped, snapshot.dropped_video_frames);
    frames_.corrupted =
        std::max(frames_.corrupted, snapshot.corrupted_video_frames);
    const bool shown =
        has_video_ && snapshot.display_width > 0 && snapshot.display_height > 0;
    display_width_ = shown ? snapshot.display_width : 0;
    display_height_ = shown ? snapshot.display_height : 0;
    if (snapshot.epoch != ticket_) {
      return;
    }
    ObserveDrops(snapshot);
    if (!AdmitPosition(snapshot)) {
      return;
    }
    snapshot_ = snapshot;
    anchor_media_ = snapshot.current_time;
    anchor_at_ = snapshot.observed_at;
    anchor_running_ = snapshot.advancing;
    if (failed_) {
      return;
    }
    for (Track& track : tracks_) {
      RelieveQuota(track);
      if (failed_) {
        return;
      }
    }
    const bool nudged = CloseGap();
    if (!EvaluateEnd()) {
      EvaluatePresentation(nudged);
    }
    for (Track& track : tracks_) {
      Evict(track);
    }
    GrantEligible();
  }

  void OnBufferedChanged(uint32_t track_id, std::vector<BufferedRange> buffered,
                         MediaTime trimmed_end) override {
    if (stopped_) {
      return;
    }
    Track* track = Find(track_id);
    if (track == nullptr) {
      return;
    }
    track->buffered = std::move(buffered);
    PruneRandomAccessPoints(*track);
    if (trimmed_end.is_finite() && track->settled_end.is_finite()) {
      track->settled_end = std::min(track->settled_end, trimmed_end);
    }
    if (failed_ || !track->appended || !track->settled_end.is_finite()) {
      return;
    }
    const MediaTime position = EstimatedTime();
    if (ContiguousEnd(*track, position) + options_.gap_tolerance <
        track->settled_end) {
      Fail(absl::DataLossError(
               "the user agent evicted media ahead of the playhead"),
           PortErrorCategory::kOutput, RecoveryHint::kRecreate);
    }
  }

  void OnStreamingChanged(bool streaming) override {
    if (stopped_) {
      return;
    }
    streaming_ = streaming;
    GrantEligible();
  }

  void OnElementError(ElementError error) override {
    if (stopped_) {
      return;
    }
    switch (error.kind) {
      case ElementErrorKind::kDecode:
        Fail(absl::DataLossError(error.message), PortErrorCategory::kDecode,
             RecoveryHint::kRecreate);
        return;
      case ElementErrorKind::kNotSupported:
        Fail(absl::UnimplementedError(error.message),
             PortErrorCategory::kCapability, RecoveryHint::kFatal);
        return;
      case ElementErrorKind::kSourceClosed:
        Fail(absl::UnavailableError(error.message), PortErrorCategory::kOutput,
             RecoveryHint::kRecreate);
        return;
      case ElementErrorKind::kPlaybackNotAllowed:
        Emit(PortError{.status = absl::PermissionDeniedError(error.message),
                       .category = PortErrorCategory::kPlatform,
                       .recovery = RecoveryHint::kTransient});
        return;
    }
  }

 private:
  void UpdateTimeline(const Timeline& timeline) {
    duration_ = timeline.duration;
    driver_->SetTimeline(timeline);
  }

  bool AdmitPosition(const ElementSnapshot& snapshot) {
    const MediaTime position = snapshot.current_time;
    const bool clamped_to_end =
        snapshot.ended && duration_.is_finite() && seek_target_ > duration_ &&
        position >= duration_ - options_.gap_tolerance &&
        position <= duration_ + options_.gap_tolerance;
    if (seek_target_.is_finite() && position != nudged_to_ && !clamped_to_end &&
        (position < seek_target_ - options_.gap_tolerance ||
         position > seek_target_ + options_.gap_tolerance)) {
      return false;
    }
    seek_target_ = MediaTime::Unknown();
    return true;
  }

  struct Frames {
    uint64_t total = 0;
    uint64_t dropped = 0;
    uint64_t corrupted = 0;
  };

  static uint64_t Since(uint64_t value, uint64_t baseline) {
    return value > baseline ? value - baseline : 0;
  }

  void ObserveDrops(const ElementSnapshot& snapshot) {
    const uint64_t total = snapshot.total_video_frames;
    const uint64_t dropped = snapshot.dropped_video_frames;
    const bool measurable =
        has_video_ && snapshot.advancing && snapshot.video_height > 0;
    const bool continuing = measurable && !drops_restart_ &&
                            snapshot.video_height == drops_height_ &&
                            total >= drops_total_ && dropped >= drops_dropped_;
    if (continuing) {
      const std::optional<DropTriggerEvent> event = drops_.RecordBatch(
          total - drops_total_, dropped - drops_dropped_,
          TimeDelta::FromMicroseconds(
              absl::ToInt64Microseconds(snapshot.observed_at)));
      if (event.has_value() &&
          (overload_height_ == 0 || snapshot.video_height < overload_height_)) {
        overload_height_ = snapshot.video_height;
      }
    } else {
      drops_.RestartWindow();
    }
    drops_total_ = total;
    drops_dropped_ = dropped;
    drops_height_ = snapshot.video_height;
    drops_restart_ = !measurable;
  }

  [[nodiscard]] absl::Status CheckTicket(SeekTicket ticket) const {
    if (stopped_) {
      return absl::FailedPreconditionError("player is stopped");
    }
    if (ticket > ticket_) {
      return absl::InvalidArgumentError("ticket is in the future");
    }
    return absl::OkStatus();
  }

  [[nodiscard]] Track* Find(uint32_t track_id) {
    const auto found = std::ranges::find(tracks_, track_id, &Track::id);
    return found == tracks_.end() ? nullptr : &*found;
  }

  [[nodiscard]] const Track* Find(uint32_t track_id) const {
    const auto found = std::ranges::find(tracks_, track_id, &Track::id);
    return found == tracks_.end() ? nullptr : &*found;
  }

  [[nodiscard]] absl::StatusOr<std::unique_ptr<FragmentMuxer>>
  CreateReplacement(const StreamInfo& stream, const FragmentMuxer& current,
                    bool& change_type) const {
    auto created = muxers_->Create(
        {.stream = stream, .decode_bias = options_.decode_bias});
    if (!created.ok()) {
      return created.status();
    }
    if (*created == nullptr) {
      return absl::InternalError("the muxer factory returned no muxer");
    }
    if ((*created)->MimeType() != current.MimeType()) {
      if (!driver_->SupportsChangeType() ||
          !driver_->IsTypeSupported((*created)->MimeType())) {
        return absl::UnimplementedError(
            "the source buffer cannot change to the new type");
      }
      change_type = true;
    }
    return created;
  }

  [[nodiscard]] absl::StatusOr<std::vector<PreparedRun>> Prepare(
      const Track& track, std::span<const EncodedSample> samples) const {
    std::vector<PreparedRun> runs;
    FragmentMuxer* muxer = track.muxer.get();
    bool needs_initialization = track.needs_initialization;
    size_t begin = 0;
    while (begin < samples.size()) {
      size_t end = begin + 1;
      while (end < samples.size() && samples[end].config_change == nullptr) {
        ++end;
      }
      PreparedRun run;
      if (samples[begin].config_change != nullptr) {
        auto created = CreateReplacement(*samples[begin].config_change, *muxer,
                                         run.change_type);
        if (!created.ok()) {
          return created.status();
        }
        run.muxer = *std::move(created);
        muxer = run.muxer.get();
        needs_initialization = true;
      }
      if (needs_initialization) {
        auto initialization = muxer->InitializationSegment();
        if (!initialization.ok()) {
          return initialization.status();
        }
        Segment segment;
        segment.bytes = *std::move(initialization);
        run.initialization = std::move(segment);
        needs_initialization = false;
      }
      auto media = muxer->MediaSegment(samples.subspan(begin, end - begin));
      if (!media.ok()) {
        return media.status();
      }
      run.media.bytes = std::move(media->bytes);
      run.media.start = media->start;
      run.media.end = media->end;
      run.media.random_access_points = std::move(media->random_access_points);
      run.media.media = true;
      runs.push_back(std::move(run));
      begin = end;
    }
    return runs;
  }

  void Submit(Track& track, Segment segment) {
    if (track.quota_hold) {
      track.held.push_back(std::move(segment));
      return;
    }
    const uint64_t id = next_operation_++;
    SharedBytes bytes = segment.bytes;
    const std::optional<MediaTime> trim_from = segment.trim_from;
    track.operations.push_back(
        {.id = id, .append = true, .segment = std::move(segment)});
    driver_->Append(id, track.id, std::move(bytes));
    if (trim_from.has_value()) {
      Remove(track, *trim_from, MediaTime::Infinite());
    }
  }

  void Truncate(Track& track, MediaTime from) {
    const auto lies_at_or_after = [from](const Segment& segment) {
      return segment.media && segment.start >= from;
    };
    const auto cut = [from](Segment& segment) {
      if (!segment.media || segment.end <= from) {
        return;
      }
      segment.end = from;
      segment.trim_from = from;
      std::erase_if(segment.random_access_points,
                    [from](MediaTime point) { return point >= from; });
    };
    for (Operation& operation : track.operations) {
      if (!operation.append) {
        continue;
      }
      if (lies_at_or_after(operation.segment)) {
        operation.segment.discarded = true;
      } else {
        cut(operation.segment);
      }
    }
    auto first = std::ranges::find_if(track.held, lies_at_or_after);
    while (first != track.held.begin() && !std::prev(first)->media) {
      --first;
    }
    track.held.erase(first, track.held.end());
    std::ranges::for_each(track.held, cut);
    std::erase_if(track.random_access_points,
                  [from](MediaTime point) { return point >= from; });
    if (track.settled_end.is_finite() && track.settled_end > from) {
      track.settled_end = from;
    }
    track.granted = false;
    track.input_closed = false;
    track.needs_initialization = true;
    end_signalled_ = false;
    if (track.appended || !track.operations.empty()) {
      Remove(track, from, MediaTime::Infinite());
    }
  }

  void Resubmit(Track& track) {
    track.quota_hold = false;
    std::deque<Segment> held = std::move(track.held);
    track.held.clear();
    for (Segment& segment : held) {
      Submit(track, std::move(segment));
    }
  }

  void SettleAppend(Track& track, Segment segment, OperationOutcome outcome) {
    if (segment.discarded) {
      if (outcome == OperationOutcome::kFailed) {
        Fail(absl::DataLossError("the source buffer rejected an append"),
             PortErrorCategory::kDecode, RecoveryHint::kRecreate);
      }
      return;
    }
    switch (outcome) {
      case OperationOutcome::kDone:
        if (!segment.media) {
          return;
        }
        track.appended = true;
        track.quota_reported = false;
        if (segment.end.is_finite() && (!track.settled_end.is_finite() ||
                                        segment.end > track.settled_end)) {
          track.settled_end = segment.end;
        }
        for (const MediaTime point : segment.random_access_points) {
          const auto place =
              std::ranges::lower_bound(track.random_access_points, point);
          if (place == track.random_access_points.end() || *place != point) {
            track.random_access_points.insert(place, point);
          }
        }
        return;
      case OperationOutcome::kQuotaExceeded:
        track.quota_hold = true;
        track.held.push_back(std::move(segment));
        if (!track.quota_reported) {
          track.quota_reported = true;
          Emit(PortError{.status = absl::ResourceExhaustedError(
                             "the source buffer quota is exhausted"),
                         .category = PortErrorCategory::kOutput,
                         .recovery = RecoveryHint::kTransient});
        }
        return;
      case OperationOutcome::kAborted:
        if (track.quota_hold) {
          track.held.push_back(std::move(segment));
        }
        return;
      case OperationOutcome::kFailed:
        Fail(absl::DataLossError("the source buffer rejected an append"),
             PortErrorCategory::kDecode, RecoveryHint::kRecreate);
        return;
    }
  }

  [[nodiscard]] static MediaTime RemovalCutoff(const Track& track,
                                               MediaTime limit) {
    if (track.type != StreamType::kVideo) {
      return limit;
    }
    const auto after =
        std::ranges::upper_bound(track.random_access_points, limit);
    if (after == track.random_access_points.begin()) {
      return MediaTime::Unknown();
    }
    return *std::prev(after);
  }

  void Remove(Track& track, MediaTime start, MediaTime end) {
    const uint64_t id = next_operation_++;
    track.operations.push_back({.id = id, .append = false, .segment = {}});
    track.removing = true;
    driver_->Remove(id, track.id, start, end);
  }

  void Evict(Track& track) {
    if (track.removing || track.quota_hold || track.buffered.empty() ||
        !snapshot_.has_value()) {
      return;
    }
    const MediaTime start = track.buffered.front().start;
    const MediaTime cutoff = RemovalCutoff(
        track, snapshot_->current_time - options_.back_buffer_goal);
    if (!cutoff.is_finite() || cutoff <= start ||
        cutoff - start < options_.eviction_step) {
      return;
    }
    Remove(track, start, cutoff);
  }

  void RelieveQuota(Track& track) {
    if (!track.quota_hold || track.removing || !track.operations.empty()) {
      return;
    }
    if (track.buffered.empty()) {
      Fail(absl::ResourceExhaustedError(
               "the source buffer rejects a segment with nothing buffered"),
           PortErrorCategory::kOutput, RecoveryHint::kFatal);
      return;
    }
    const MediaTime position = EstimatedTime();
    const MediaTime start = track.buffered.front().start;
    for (const MediaTime limit :
         {position - options_.back_buffer_goal, position}) {
      const MediaTime cutoff = RemovalCutoff(track, limit);
      if (cutoff.is_finite() && cutoff > start) {
        Remove(track, start, cutoff);
        return;
      }
    }
    const MediaTime end = track.buffered.back().end;
    if (end <= position) {
      Remove(track, start, end);
    }
  }

  static void PruneRandomAccessPoints(Track& track) {
    if (track.buffered.empty()) {
      track.random_access_points.clear();
      return;
    }
    const auto first = std::ranges::lower_bound(track.random_access_points,
                                                track.buffered.front().start);
    track.random_access_points.erase(track.random_access_points.begin(), first);
  }

  [[nodiscard]] MediaTime ContiguousEnd(const Track& track,
                                        MediaTime position) const {
    MediaTime end = position;
    for (const BufferedRange& range : track.buffered) {
      if (range.end <= end) {
        continue;
      }
      if (range.start > end + options_.gap_tolerance) {
        break;
      }
      end = range.end;
    }
    return end;
  }

  [[nodiscard]] bool NothingBuffered(MediaTime position) const {
    return std::ranges::none_of(tracks_, [position](const Track& track) {
      return std::ranges::any_of(track.buffered,
                                 [position](const BufferedRange& range) {
                                   return Contains(range, position);
                                 });
    });
  }

  bool CloseGap() {
    if (!snapshot_.has_value() || snapshot_->advancing || snapshot_->ended ||
        presentation_ == Presentation::kEnded) {
      return false;
    }
    const MediaTime position = snapshot_->current_time;
    const bool leading_gap = initial_generation_ &&
                             presentation_ == Presentation::kPending &&
                             NothingBuffered(position);
    MediaTime target = MediaTime::Unknown();
    for (const Track& track : tracks_) {
      const auto ahead = std::ranges::find_if(
          track.buffered, [position](const BufferedRange& range) {
            return range.end > position;
          });
      if (ahead == track.buffered.end()) {
        if (track.input_closed) {
          continue;
        }
        return false;
      }
      if (Contains(*ahead, position)) {
        continue;
      }
      if (!leading_gap && ahead->start - position > options_.gap_tolerance) {
        return false;
      }
      if (!target.is_finite() || ahead->start > target) {
        target = ahead->start;
      }
    }
    if (!target.is_finite() || nudged_to_ == target) {
      return false;
    }
    for (const Track& track : tracks_) {
      const bool covered = std::ranges::any_of(
          track.buffered, [target](const BufferedRange& range) {
            return Contains(range, target);
          });
      if (!covered &&
          !(track.input_closed &&
            (track.buffered.empty() || track.buffered.back().end <= target))) {
        return false;
      }
    }
    nudged_to_ = target;
    driver_->SetCurrentTime(target);
    return true;
  }

  void FinishInput() {
    if (end_signalled_) {
      return;
    }
    for (const Track& track : tracks_) {
      if (!track.input_closed || !track.operations.empty() ||
          !track.held.empty()) {
        return;
      }
    }
    end_signalled_ = true;
    driver_->EndOfStream();
  }

  bool EvaluateEnd() {
    if (presentation_ == Presentation::kEnded) {
      return true;
    }
    if (!end_signalled_) {
      return false;
    }
    const bool appended = std::ranges::any_of(
        tracks_, [](const Track& track) { return track.appended; });
    if (appended && !(snapshot_.has_value() && snapshot_->ended)) {
      return false;
    }
    presentation_ = Presentation::kEnded;
    for (const Track& track : tracks_) {
      Emit(StateChanged{.state = PlayerState::kEndOfStream,
                        .track_id = track.id});
    }
    Emit(StateChanged{.state = PlayerState::kEndOfStream,
                      .track_id = std::nullopt});
    return true;
  }

  void EvaluatePresentation(bool nudged) {
    if (!snapshot_.has_value()) {
      return;
    }
    const bool element_advancing = snapshot_->advancing;
    const bool seeking = snapshot_->seeking;
    const bool element_ended = snapshot_->ended;
    const ElementReadyState ready_state = snapshot_->ready_state;
    const bool advancing = element_advancing && rate_ > 0.0;
    if (presentation_ == Presentation::kPending) {
      const bool filled = std::ranges::all_of(tracks_, [](const Track& track) {
        return track.appended || track.input_closed;
      });
      if (!filled || seeking ||
          ready_state < ElementReadyState::kHaveCurrentData) {
        return;
      }
      presentation_ = Presentation::kReady;
      Emit(
          StateChanged{.state = PlayerState::kReady, .track_id = std::nullopt});
    }
    if (presentation_ == Presentation::kStarved && !seeking &&
        ready_state >= ElementReadyState::kHaveFutureData) {
      presentation_ = Presentation::kReady;
      Emit(
          StateChanged{.state = PlayerState::kReady, .track_id = std::nullopt});
    }
    if (presentation_ == Presentation::kReady && advancing) {
      presentation_ = Presentation::kPresenting;
      Emit(StateChanged{.state = PlayerState::kPresenting,
                        .track_id = std::nullopt});
    } else if (presentation_ == Presentation::kPresenting &&
               !element_advancing && !nudged) {
      const bool ran_dry = rate_ > 0.0 && !seeking && !element_ended &&
                           ready_state < ElementReadyState::kHaveFutureData;
      presentation_ = ran_dry ? Presentation::kStarved : Presentation::kReady;
      Emit(StateChanged{
          .state = ran_dry ? PlayerState::kStarved : PlayerState::kReady,
          .track_id = std::nullopt});
    }
  }

  [[nodiscard]] static size_t UnsettledSegments(const Track& track) {
    const auto media =
        std::ranges::count_if(track.operations, [](const Operation& operation) {
          return operation.append && operation.segment.media &&
                 !operation.segment.discarded;
        });
    return static_cast<size_t>(media) + track.held.size();
  }

  void GrantEligible() {
    if (stopped_ || failed_ || !streaming_) {
      return;
    }
    for (Track& track : tracks_) {
      if (track.granted || track.input_closed || track.quota_hold ||
          UnsettledSegments(track) >= options_.max_unsettled_segments) {
        continue;
      }
      track.granted = true;
      Emit(NeedsData{.track_id = track.id, .max_samples = track.max_samples});
      if (stopped_ || failed_) {
        return;
      }
    }
  }

  void ScheduleService() {
    if (service_scheduled_ || stopped_) {
      return;
    }
    service_scheduled_ = true;
    const absl::Status posted = control_->PostTask(
        [weak = weak_from_this()] {
          if (const std::shared_ptr<Core> self = weak.lock()) {
            self->Service();
          }
        },
        absl::ZeroDuration());
    if (!posted.ok()) {
      service_scheduled_ = false;
      failed_ = true;
    }
  }

  void Service() {
    service_scheduled_ = false;
    if (stopped_ || failed_) {
      return;
    }
    FinishInput();
    EvaluateEnd();
    GrantEligible();
  }

  void StartGeneration(SeekTicket ticket, MediaTime position) {
    ticket_ = ticket;
    initial_generation_ = false;
    seek_target_ = MediaTime::Unknown();
    anchor_media_ = position;
    anchor_at_ = now_();
    anchor_running_ = false;
    snapshot_.reset();
    nudged_to_ = MediaTime::Unknown();
    presentation_ = Presentation::kPending;
    end_signalled_ = false;
    baseline_ = frames_;
    drops_restart_ = true;
    for (Track& track : tracks_) {
      track.needs_initialization = true;
      track.granted = false;
      track.input_closed = false;
      track.quota_hold = false;
      track.quota_reported = false;
      track.removing = false;
      track.appended = false;
      track.operations.clear();
      track.held.clear();
      track.buffered.clear();
      track.random_access_points.clear();
      track.settled_end = MediaTime::Unknown();
    }
  }

  [[nodiscard]] MediaTime EstimatedTime() const {
    MediaTime time = anchor_media_;
    if (!anchor_running_ || rate_ <= 0.0) {
      return time;
    }
    const absl::Duration elapsed =
        std::min(now_() - anchor_at_, options_.max_extrapolation);
    if (elapsed <= absl::ZeroDuration()) {
      return time;
    }
    time = time + TimeDelta::FromMicroseconds(static_cast<int64_t>(std::llround(
                      absl::ToDoubleMicroseconds(elapsed) * rate_)));
    MediaTime limit = MediaTime::Unknown();
    for (const Track& track : tracks_) {
      for (const BufferedRange& range : track.buffered) {
        if (Contains(range, anchor_media_) &&
            (!limit.is_finite() || range.end < limit)) {
          limit = range.end;
        }
      }
    }
    return limit.is_finite() ? std::min(time, limit) : time;
  }

  void Fail(absl::Status status, PortErrorCategory category,
            RecoveryHint recovery) {
    if (failed_) {
      return;
    }
    failed_ = true;
    Emit(PortError{.status = std::move(status),
                   .category = category,
                   .recovery = recovery});
  }

  void Emit(std::variant<NeedsData, StateChanged, PortError> detail) {
    if (stopped_ || callbacks_ == nullptr) {
      return;
    }
    const CallbackScope scope;
    const absl::Status delivered = callbacks_->OnEvent(
        PlayerEvent{.ticket = ticket_, .detail = std::move(detail)});
    if (!delivered.ok()) {
      failed_ = true;
    }
  }

  SeekTicket ticket_;
  DropAttribution drops_;
  std::shared_ptr<PlayerCallbacks> callbacks_;
  std::unique_ptr<MediaSourceDriver> driver_;
  std::shared_ptr<FragmentMuxerFactory> muxers_;
  std::shared_ptr<ControlTaskRunner> control_;
  std::function<absl::Duration()> now_;
  MsePlayerOptions options_;
  std::vector<Track> tracks_;
  bool has_video_;
  std::optional<ElementSnapshot> snapshot_;
  MediaTime duration_ = MediaTime::Unknown();
  MediaTime seek_target_ = MediaTime::Unknown();
  bool initial_generation_ = true;
  Presentation presentation_ = Presentation::kPending;
  MediaTime anchor_media_ = MediaTime::Zero();
  absl::Duration anchor_at_;
  bool anchor_running_ = false;
  MediaTime nudged_to_ = MediaTime::Unknown();
  double rate_ = 0.0;
  Frames frames_;
  Frames baseline_;
  uint64_t drops_total_ = 0;
  uint64_t drops_dropped_ = 0;
  int32_t drops_height_ = 0;
  bool drops_restart_ = true;
  int32_t display_width_ = 0;
  int32_t display_height_ = 0;
  int32_t overload_height_ = 0;
  uint64_t next_operation_ = 1;
  bool streaming_ = true;
  bool end_signalled_ = false;
  bool service_scheduled_ = false;
  bool failed_ = false;
  bool stopped_ = false;
};

class MsePlayer final : public Player {
 public:
  explicit MsePlayer(std::shared_ptr<Core> core) : core_(std::move(core)) {}
  MsePlayer(const MsePlayer&) = delete;
  MsePlayer& operator=(const MsePlayer&) = delete;
  ~MsePlayer() override { core_->Stop().IgnoreError(); }

  absl::Status WriteSamples(SeekTicket ticket, uint32_t track_id,
                            std::span<const EncodedSample> samples) override {
    const PortCallScope scope;
    return core_->WriteSamples(ticket, track_id, samples);
  }
  absl::Status WriteFragment(
      [[maybe_unused]] SeekTicket ticket,
      [[maybe_unused]] uint32_t requested_track,
      [[maybe_unused]] const MediaFragment& fragment) override {
    const PortCallScope scope;
    return absl::FailedPreconditionError("the player takes samples");
  }
  absl::Status EndOfStream(SeekTicket ticket, uint32_t track_id) override {
    const PortCallScope scope;
    return core_->EndOfStream(ticket, track_id);
  }
  absl::Status Seek(SeekTicket ticket, MediaTime position) override {
    const PortCallScope scope;
    return core_->Seek(ticket, position);
  }
  absl::Status Flush(SeekTicket ticket) override {
    const PortCallScope scope;
    return core_->Flush(ticket);
  }
  absl::Status TruncateTrack(SeekTicket ticket, uint32_t track_id,
                             MediaTime from) override {
    const PortCallScope scope;
    return core_->TruncateTrack(ticket, track_id, from);
  }
  absl::Status SetPlaybackRate(double rate) override {
    const PortCallScope scope;
    return core_->SetPlaybackRate(rate);
  }
  absl::Status SetTimeline(const Timeline& timeline) override {
    const PortCallScope scope;
    return core_->SetTimeline(timeline);
  }
  absl::Status SetPreservesPitch(bool preserves_pitch) override {
    const PortCallScope scope;
    return core_->SetPreservesPitch(preserves_pitch);
  }
  absl::Status SetVolume(double volume) override {
    const PortCallScope scope;
    return core_->SetVolume(volume);
  }
  absl::Status SetBounds(uint32_t track_id, OutputBounds bounds) override {
    const PortCallScope scope;
    return core_->SetBounds(track_id, bounds);
  }
  [[nodiscard]] absl::StatusOr<PlaybackSnapshot> GetSnapshot() const override {
    const PortCallScope scope;
    return core_->GetSnapshot();
  }
  [[nodiscard]] absl::StatusOr<std::optional<DecodedVideoFrame>>
  GetCurrentFrame([[maybe_unused]] uint32_t track_id) const override {
    const PortCallScope scope;
    return absl::InvalidArgumentError(
        "the media element presents video outside the engine");
  }
  absl::Status Stop() override {
    const PortCallScope scope;
    return core_->Stop();
  }

 private:
  std::shared_ptr<Core> core_;
};

absl::Status ValidateConfig(const PlayerConfig& config,
                            const std::shared_ptr<PlayerCallbacks>& callbacks,
                            const MsePlayerDependencies& dependencies) {
  if (callbacks == nullptr || dependencies.driver == nullptr ||
      dependencies.muxers == nullptr || dependencies.control == nullptr ||
      !dependencies.now) {
    return absl::InvalidArgumentError("a player dependency is missing");
  }
  if (config.api_version != kApiVersion) {
    return absl::InvalidArgumentError("port contract version mismatch");
  }
  if (config.initial_ticket == 0) {
    return absl::InvalidArgumentError("the initial ticket must not be zero");
  }
  if (config.streams.empty()) {
    return absl::InvalidArgumentError("a player needs a stream");
  }
  if (config.input_mode != InputMode::kSamples) {
    return absl::UnimplementedError("the player takes samples only");
  }
  const MsePlayerOptions& options = dependencies.options;
  if (options.video_samples_per_grant == 0 ||
      options.audio_samples_per_grant == 0 ||
      options.max_unsettled_segments == 0 || !options.decode_bias.is_finite() ||
      options.decode_bias < TimeDelta::Zero() ||
      !options.back_buffer_goal.is_finite() ||
      options.back_buffer_goal < TimeDelta::Zero() ||
      !options.eviction_step.is_finite() ||
      options.eviction_step <= TimeDelta::Zero() ||
      !options.gap_tolerance.is_finite() ||
      options.gap_tolerance < TimeDelta::Zero() ||
      !options.truncation_guard.is_finite() ||
      options.truncation_guard < TimeDelta::Zero()) {
    return absl::InvalidArgumentError("invalid player options");
  }
  return absl::OkStatus();
}

}

absl::StatusOr<std::unique_ptr<Player>> CreateMsePlayer(
    const PlayerConfig& config, std::shared_ptr<PlayerCallbacks> callbacks,
    MsePlayerDependencies dependencies) {
  if (absl::Status status = ValidateConfig(config, callbacks, dependencies);
      !status.ok()) {
    return status;
  }
  std::vector<Track> tracks;
  size_t video_tracks = 0;
  size_t audio_tracks = 0;
  for (const StreamConfig& stream : config.streams) {
    const uint32_t id = stream.info.track_id;
    if (std::ranges::find(tracks, id, &Track::id) != tracks.end()) {
      return absl::InvalidArgumentError("duplicate track identifier");
    }
    const StreamType type = stream.info.type();
    if (type == StreamType::kText) {
      return absl::UnimplementedError("text streams are rendered by the UI");
    }
    if (stream.encryption_scheme.has_value()) {
      return absl::UnimplementedError(
          "encrypted streams need the media key path");
    }
    if (type == StreamType::kVideo &&
        stream.output_mode != OutputMode::kPunchOut) {
      return absl::UnimplementedError(
          "the media element presents video in punch-out mode only");
    }
    size_t& count = type == StreamType::kVideo ? video_tracks : audio_tracks;
    if (++count > 1) {
      return absl::UnimplementedError(
          "one video and one audio stream are supported");
    }
    auto muxer = dependencies.muxers->Create(
        {.stream = stream.info,
         .decode_bias = dependencies.options.decode_bias});
    if (!muxer.ok()) {
      return muxer.status();
    }
    if (*muxer == nullptr) {
      return absl::InternalError("the muxer factory returned no muxer");
    }
    if (!dependencies.driver->IsTypeSupported((*muxer)->MimeType())) {
      return absl::UnimplementedError(
          "the media source does not support the stream type");
    }
    Track track;
    track.id = id;
    track.type = type;
    track.max_samples = type == StreamType::kVideo
                            ? dependencies.options.video_samples_per_grant
                            : dependencies.options.audio_samples_per_grant;
    track.muxer = *std::move(muxer);
    tracks.push_back(std::move(track));
  }
  auto core = std::make_shared<Core>(
      config.initial_ticket, config.decoder, std::move(callbacks),
      std::move(dependencies), std::move(tracks));
  if (absl::Status opened = core->Open(config); !opened.ok()) {
    return opened;
  }
  return std::make_unique<MsePlayer>(std::move(core));
}

}
