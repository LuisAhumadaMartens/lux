#include "fake_media_source.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/shared_bytes.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/web/mse/fragment_muxer.h"
#include "penumbra/web/mse/media_source_driver.h"

namespace penumbra::web::test {
namespace {

constexpr size_t kHeaderSize = 17;
constexpr TimeDelta kFutureData = TimeDelta::FromMilliseconds(100);

void PutTime(std::vector<uint8_t>& bytes, size_t offset, MediaTime time) {
  const int64_t micros = time.InMicroseconds();
  std::memcpy(std::span<uint8_t>(bytes).subspan(offset).data(), &micros,
              sizeof(micros));
}

MediaTime GetTime(const SharedBytes& bytes, size_t offset) {
  int64_t micros = 0;
  std::memcpy(&micros, bytes.span().subspan(offset).data(), sizeof(micros));
  return MediaTime::FromMicroseconds(micros);
}

std::vector<BufferedRange> Merge(std::vector<FakeSegment> segments) {
  std::ranges::sort(segments, {}, &FakeSegment::start);
  std::vector<BufferedRange> ranges;
  for (const FakeSegment& segment : segments) {
    if (!ranges.empty() && segment.start <= ranges.back().end) {
      ranges.back().end = std::max(ranges.back().end, segment.end);
    } else {
      ranges.push_back({.start = segment.start, .end = segment.end});
    }
  }
  return ranges;
}

class FakeFragmentMuxer final : public FragmentMuxer {
 public:
  FakeFragmentMuxer(std::string mime_type,
                    std::shared_ptr<FakeFragmentMuxerFactory::State> state)
      : mime_type_(std::move(mime_type)), state_(std::move(state)) {}

  [[nodiscard]] const std::string& MimeType() const override {
    return mime_type_;
  }

  [[nodiscard]] absl::StatusOr<SharedBytes> InitializationSegment() override {
    if (absl::Status status =
            std::exchange(state_->next_initialization, absl::OkStatus());
        !status.ok()) {
      return status;
    }
    return EncodeFakeSegment({.media = false,
                              .start = MediaTime::Zero(),
                              .end = MediaTime::Zero(),
                              .size = kHeaderSize});
  }

  [[nodiscard]] absl::StatusOr<MuxedSegment> MediaSegment(
      std::span<const EncodedSample> samples) override {
    if (absl::Status status =
            std::exchange(state_->next_media, absl::OkStatus());
        !status.ok()) {
      return status;
    }
    MuxedSegment segment;
    segment.start = MediaTime::Infinite();
    segment.end = MediaTime::NegativeInfinite();
    size_t size = kHeaderSize;
    for (const EncodedSample& sample : samples) {
      const std::optional<MediaTime> start =
          ToMediaTime(sample.pts, Rounding::kNearest);
      const std::optional<TimeDelta> duration =
          ToTimeDelta(sample.duration, Rounding::kNearest);
      if (!start.has_value() || !start->is_finite() || !duration.has_value() ||
          !duration->is_finite()) {
        return absl::InvalidArgumentError("sample timing is missing");
      }
      segment.start = std::min(segment.start, *start);
      segment.end = std::max(segment.end, *start + *duration);
      if (sample.key_frame) {
        segment.random_access_points.push_back(*start);
      }
      size += sample.data.size();
    }
    segment.bytes = EncodeFakeSegment({.media = true,
                                       .start = segment.start,
                                       .end = segment.end,
                                       .size = size});
    return segment;
  }

 private:
  std::string mime_type_;
  std::shared_ptr<FakeFragmentMuxerFactory::State> state_;
};

}

SharedBytes EncodeFakeSegment(const FakeSegment& segment) {
  std::vector<uint8_t> bytes(std::max(segment.size, kHeaderSize));
  bytes[0] = segment.media ? 'M' : 'I';
  PutTime(bytes, 1, segment.start);
  PutTime(bytes, 9, segment.end);
  return SharedBytes::Adopt(std::move(bytes));
}

std::optional<FakeSegment> DecodeFakeSegment(const SharedBytes& bytes) {
  if (bytes.size() < kHeaderSize ||
      (bytes.span()[0] != 'M' && bytes.span()[0] != 'I')) {
    return std::nullopt;
  }
  return FakeSegment{.media = bytes.span()[0] == 'M',
                     .start = GetTime(bytes, 1),
                     .end = GetTime(bytes, 9),
                     .size = bytes.size()};
}

std::string FakeMimeType(const StreamInfo& stream) {
  const std::string_view container =
      stream.type() == StreamType::kAudio ? "audio/mp4" : "video/mp4";
  return std::string(container) + "; codecs=\"" + stream.codec_string + "\"";
}

absl::StatusOr<std::unique_ptr<FragmentMuxer>> FakeFragmentMuxerFactory::Create(
    const FragmentMuxerConfig& config) {
  if (absl::Status status =
          std::exchange(state_->next_create, absl::OkStatus());
      !status.ok()) {
    return status;
  }
  if (config.stream.codec == CodecId::kUnknown) {
    return absl::UnimplementedError("unknown codec");
  }
  state_->created.push_back(config);
  return std::make_unique<FakeFragmentMuxer>(FakeMimeType(config.stream),
                                             state_);
}

class FakeMediaSource::Driver final : public MediaSourceDriver {
 public:
  explicit Driver(FakeMediaSource* source) : source_(source) {}

  [[nodiscard]] bool IsTypeSupported(
      std::string_view mime_type) const override {
    return !source_->unsupported_types.contains(std::string(mime_type));
  }
  [[nodiscard]] bool SupportsChangeType() const override {
    return source_->supports_change_type;
  }
  void Open(OpenRequest request, MediaSourceClient* client) override {
    source_->Open(std::move(request), client);
  }
  void SetTimeline(const Timeline& timeline) override {
    source_->SetTimeline(timeline);
  }
  void Append(uint64_t operation, uint32_t track_id,
              SharedBytes bytes) override {
    source_->Append(operation, track_id, std::move(bytes));
  }
  void Remove(uint64_t operation, uint32_t track_id, MediaTime start,
              MediaTime end) override {
    source_->Remove(operation, track_id, start, end);
  }
  void ChangeType(uint32_t track_id, std::string mime_type) override {
    source_->Record({.name = "change_type",
                     .track_id = track_id,
                     .text = std::move(mime_type)});
  }
  void Reset(SeekTicket epoch, std::optional<MediaTime> position) override {
    source_->Reset(epoch, position);
  }
  void SetCurrentTime(MediaTime position) override {
    source_->SetCurrentTime(position);
  }
  void SetPlaybackRate(double rate) override { source_->SetPlaybackRate(rate); }
  void SetPreservesPitch(bool preserves_pitch) override {
    source_->Record({.name = "preserves_pitch",
                     .text = {},
                     .value = preserves_pitch ? 1.0 : 0.0});
  }
  void SetVolume(double volume) override {
    source_->Record({.name = "volume", .text = {}, .value = volume});
  }
  void EndOfStream() override { source_->EndOfStream(); }
  void Close() override { source_->Close(); }

 private:
  FakeMediaSource* source_;
};

std::unique_ptr<MediaSourceDriver> FakeMediaSource::CreateDriver() {
  return std::make_unique<Driver>(this);
}

void FakeMediaSource::Record(FakeCommand command) {
  if (command.name != "open" && !opened_) {
    violations_.push_back(command.name + " before open");
  }
  if (closed_) {
    violations_.push_back(command.name + " after close");
  }
  commands_.push_back(std::move(command));
  if (on_command_) {
    on_command_();
  }
}

void FakeMediaSource::Open(OpenRequest request, MediaSourceClient* client) {
  if (opened_) {
    violations_.emplace_back("opened twice");
  }
  if (client == nullptr) {
    violations_.emplace_back("open without a client");
  }
  opened_ = true;
  client_ = client;
  epoch_ = request.epoch;
  for (const SourceBufferSpec& buffer : request.buffers) {
    stored_[buffer.track_id];
  }
  request_ = std::move(request);
  Record({.name = "open", .text = {}});
}

void FakeMediaSource::SetTimeline(const Timeline& timeline) {
  Record({.name = "timeline", .text = {}});
  if (pending_.empty()) {
    timeline_ = timeline;
    return;
  }
  pending_timeline_ = timeline;
}

void FakeMediaSource::CheckOperation(uint64_t operation, uint32_t track_id) {
  if (operation <= last_operation_) {
    violations_.emplace_back("operation identifiers must increase");
  }
  last_operation_ = operation;
  if (!stored_.contains(track_id)) {
    violations_.emplace_back("operation on an unknown buffer");
  }
}

void FakeMediaSource::Append(uint64_t operation, uint32_t track_id,
                             SharedBytes bytes) {
  CheckOperation(operation, track_id);
  const std::optional<FakeSegment> segment = DecodeFakeSegment(bytes);
  Record({.name = "append",
          .track_id = track_id,
          .operation = operation,
          .start = segment.has_value() ? segment->start : MediaTime::Unknown(),
          .end = segment.has_value() ? segment->end : MediaTime::Unknown(),
          .text = {},
          .media = segment.has_value() && segment->media});
  end_requested_ = false;
  pending_.push_back({.operation = operation,
                      .track_id = track_id,
                      .append = true,
                      .bytes = std::move(bytes)});
}

void FakeMediaSource::Remove(uint64_t operation, uint32_t track_id,
                             MediaTime start, MediaTime end) {
  CheckOperation(operation, track_id);
  if (!(start < end)) {
    violations_.emplace_back("removal range is empty");
  }
  end_requested_ = false;
  Record({.name = "remove",
          .track_id = track_id,
          .operation = operation,
          .start = start,
          .end = end,
          .text = {}});
  pending_.push_back({.operation = operation,
                      .track_id = track_id,
                      .append = false,
                      .bytes = {},
                      .start = start,
                      .end = end});
}

void FakeMediaSource::Reset(SeekTicket epoch,
                            std::optional<MediaTime> position) {
  if (epoch <= epoch_) {
    violations_.emplace_back("reset epochs must increase");
  }
  Record({.name = "reset",
          .start = position.value_or(MediaTime::Unknown()),
          .text = {},
          .value = static_cast<double>(epoch)});
  epoch_ = epoch;
  for (Pending& pending : pending_) {
    pending.aborted = true;
  }
  for (auto& [track_id, segments] : stored_) {
    segments.clear();
  }
  end_requested_ = false;
  if (position.has_value()) {
    current_time_ = *position;
    seeking_ = true;
  }
}

void FakeMediaSource::SetCurrentTime(MediaTime position) {
  Record({.name = "current_time", .start = position, .text = {}});
  current_time_ = position;
  seeking_ = true;
}

void FakeMediaSource::SetPlaybackRate(double rate) {
  Record({.name = "rate", .text = {}, .value = rate});
  rate_ = rate;
}

void FakeMediaSource::EndOfStream() {
  if (!pending_.empty()) {
    violations_.emplace_back("end of stream with operations in flight");
  }
  Record({.name = "end_of_stream", .text = {}});
  end_requested_ = true;
}

void FakeMediaSource::Close() {
  Record({.name = "close", .text = {}});
  closed_ = true;
  client_ = nullptr;
  pending_.clear();
}

OperationOutcome FakeMediaSource::SettleAppend(
    const Pending& pending, std::vector<FakeSegment>& segments) {
  const std::optional<FakeSegment> segment = DecodeFakeSegment(pending.bytes);
  size_t used = 0;
  for (const FakeSegment& stored : segments) {
    used += stored.size;
  }
  const auto quota = quota_bytes.find(pending.track_id);
  if (std::exchange(fail_next_append, false) || !segment.has_value()) {
    return OperationOutcome::kFailed;
  }
  if (quota != quota_bytes.end() && used + segment->size > quota->second) {
    for (Pending& later : pending_) {
      if (later.track_id == pending.track_id && later.append) {
        later.aborted = true;
      }
    }
    return OperationOutcome::kQuotaExceeded;
  }
  if (segment->media) {
    segments.push_back(*segment);
  }
  return OperationOutcome::kDone;
}

size_t FakeMediaSource::Settle() { return Settle(pending_.size()); }

size_t FakeMediaSource::Settle(size_t count) {
  size_t settled = 0;
  while (settled < count && !pending_.empty() && client_ != nullptr) {
    Pending pending = std::move(pending_.front());
    pending_.pop_front();
    ++settled;
    OperationResult result;
    result.operation = pending.operation;
    result.track_id = pending.track_id;
    std::vector<FakeSegment>& segments = stored_[pending.track_id];
    if (pending.aborted) {
      result.outcome = OperationOutcome::kAborted;
    } else if (pending.append) {
      result.outcome = SettleAppend(pending, segments);
    } else {
      std::erase_if(segments, [&pending](const FakeSegment& stored) {
        return stored.start >= pending.start && stored.start < pending.end;
      });
    }
    result.buffered = Merge(segments);
    client_->OnOperation(std::move(result));
  }
  if (pending_.empty() && pending_timeline_.has_value()) {
    timeline_ = *pending_timeline_;
    pending_timeline_.reset();
  }
  return settled;
}

std::vector<BufferedRange> FakeMediaSource::Buffered(uint32_t track_id) const {
  const auto found = stored_.find(track_id);
  return found == stored_.end() ? std::vector<BufferedRange>{}
                                : Merge(found->second);
}

bool FakeMediaSource::StreamEnded() const {
  return end_requested_ && pending_.empty();
}

MediaTime FakeMediaSource::HighestEnd() const {
  MediaTime highest = MediaTime::Unknown();
  for (const auto& [track_id, segments] : stored_) {
    for (const FakeSegment& segment : segments) {
      if (!highest.is_finite() || segment.end > highest) {
        highest = segment.end;
      }
    }
  }
  return highest;
}

MediaTime FakeMediaSource::PlayableEnd() const {
  MediaTime playable = MediaTime::Unknown();
  const MediaTime highest = HighestEnd();
  for (const auto& [track_id, segments] : stored_) {
    MediaTime end = current_time_;
    for (const BufferedRange& range : Merge(segments)) {
      if (range.start <= current_time_ && current_time_ < range.end) {
        end = range.end;
      }
    }
    if (StreamEnded() && highest.is_finite()) {
      const std::vector<BufferedRange> ranges = Merge(segments);
      if (ranges.empty() || ranges.back().end <= end ||
          ranges.back().end <= current_time_) {
        end = highest;
      }
    }
    if (!playable.is_finite() || end < playable) {
      playable = end;
    }
  }
  return playable.is_finite() ? playable : current_time_;
}

bool FakeMediaSource::Ended() const {
  const MediaTime highest = HighestEnd();
  return StreamEnded() && highest.is_finite() && current_time_ >= highest;
}

ElementReadyState FakeMediaSource::ReadyState() const {
  if (!HighestEnd().is_finite()) {
    return ElementReadyState::kHaveNothing;
  }
  if (Ended()) {
    return ElementReadyState::kHaveCurrentData;
  }
  const TimeDelta ahead = PlayableEnd() - current_time_;
  if (ahead <= TimeDelta::Zero()) {
    return ElementReadyState::kHaveMetadata;
  }
  if (ahead < kFutureData && !StreamEnded()) {
    return ElementReadyState::kHaveCurrentData;
  }
  return ElementReadyState::kHaveEnoughData;
}

bool FakeMediaSource::Advancing() const {
  return rate_ > 0.0 && playback_allowed && !seeking_ && !Ended() &&
         ReadyState() >= ElementReadyState::kHaveFutureData;
}

void FakeMediaSource::Refresh() {
  if (seeking_ && ReadyState() >= ElementReadyState::kHaveCurrentData) {
    seeking_ = false;
  }
}

ElementSnapshot FakeMediaSource::Snapshot() const {
  ElementSnapshot snapshot;
  snapshot.epoch = epoch_;
  snapshot.observed_at = *clock_;
  snapshot.current_time = current_time_;
  snapshot.ready_state = ReadyState();
  snapshot.seeking = seeking_;
  snapshot.ended = Ended();
  snapshot.advancing = Advancing();
  snapshot.total_video_frames = total_video_frames;
  snapshot.dropped_video_frames = dropped_video_frames;
  snapshot.corrupted_video_frames = corrupted_video_frames;
  snapshot.display_width = display_width;
  snapshot.display_height = display_height;
  snapshot.video_height = video_height;
  return snapshot;
}

void FakeMediaSource::Notify() {
  Refresh();
  if (client_ != nullptr) {
    client_->OnElement(Snapshot());
  }
}

void FakeMediaSource::Deliver(const ElementSnapshot& snapshot) {
  if (client_ != nullptr) {
    client_->OnElement(snapshot);
  }
}

void FakeMediaSource::Deliver(OperationResult result) {
  if (client_ != nullptr) {
    client_->OnOperation(std::move(result));
  }
}

void FakeMediaSource::Play(absl::Duration elapsed) {
  Refresh();
  *clock_ += elapsed;
  if (!Advancing()) {
    return;
  }
  const MediaTime target =
      current_time_ +
      TimeDelta::FromMicroseconds(static_cast<int64_t>(
          std::llround(absl::ToDoubleMicroseconds(elapsed) * rate_)));
  current_time_ = std::min(target, PlayableEnd());
}

void FakeMediaSource::EvictByUserAgent(uint32_t track_id, MediaTime start,
                                       MediaTime end) {
  std::vector<FakeSegment>& segments = stored_[track_id];
  std::erase_if(segments, [start, end](const FakeSegment& stored) {
    return stored.start >= start && stored.start < end;
  });
  if (client_ != nullptr) {
    client_->OnBufferedChanged(track_id, Merge(segments), MediaTime::Unknown());
  }
}

void FakeMediaSource::TrimByDriver(uint32_t track_id, MediaTime end) {
  std::vector<FakeSegment>& segments = stored_[track_id];
  std::erase_if(segments, [end](const FakeSegment& stored) {
    return stored.start >= end;
  });
  if (client_ != nullptr) {
    client_->OnBufferedChanged(track_id, Merge(segments), end);
  }
}

void FakeMediaSource::SetStreaming(bool streaming) {
  if (client_ != nullptr) {
    client_->OnStreamingChanged(streaming);
  }
}

void FakeMediaSource::RaiseError(ElementError error) {
  if (client_ != nullptr) {
    client_->OnElementError(std::move(error));
  }
}

std::vector<FakeCommand> FakeMediaSource::TakeCommands() {
  return std::exchange(commands_, {});
}

}
