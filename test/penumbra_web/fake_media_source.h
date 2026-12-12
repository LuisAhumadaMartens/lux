#ifndef TEST_PENUMBRA_WEB_FAKE_MEDIA_SOURCE_H_
#define TEST_PENUMBRA_WEB_FAKE_MEDIA_SOURCE_H_

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/web/mse/fragment_muxer.h"
#include "penumbra/web/mse/media_source_driver.h"

namespace penumbra::web::test {

struct FakeSegment {
  bool media = false;
  MediaTime start = MediaTime::Zero();
  MediaTime end = MediaTime::Zero();
  size_t size = 0;
};

[[nodiscard]] SharedBytes EncodeFakeSegment(const FakeSegment& segment);
[[nodiscard]] std::optional<FakeSegment> DecodeFakeSegment(
    const SharedBytes& bytes);
[[nodiscard]] std::string FakeMimeType(const StreamInfo& stream);

class FakeFragmentMuxerFactory final : public FragmentMuxerFactory {
 public:
  struct State {
    std::vector<FragmentMuxerConfig> created;
    absl::Status next_create = absl::OkStatus();
    absl::Status next_initialization = absl::OkStatus();
    absl::Status next_media = absl::OkStatus();
  };

  [[nodiscard]] absl::StatusOr<std::unique_ptr<FragmentMuxer>> Create(
      const FragmentMuxerConfig& config) override;
  [[nodiscard]] State& MutableState() { return *state_; }

 private:
  std::shared_ptr<State> state_ = std::make_shared<State>();
};

struct FakeCommand {
  std::string name;
  uint32_t track_id = 0;
  uint64_t operation = 0;
  MediaTime start = MediaTime::Unknown();
  MediaTime end = MediaTime::Unknown();
  std::string text;
  double value = 0.0;
  bool media = false;
};

class FakeMediaSource {
 public:
  explicit FakeMediaSource(absl::Duration* clock,
                           std::function<void()> on_command = {})
      : clock_(clock), on_command_(std::move(on_command)) {}

  [[nodiscard]] std::unique_ptr<MediaSourceDriver> CreateDriver();

  size_t Settle();
  size_t Settle(size_t count);
  void Notify();
  void Deliver(const ElementSnapshot& snapshot);
  void Deliver(OperationResult result);
  void Play(absl::Duration elapsed);
  void EvictByUserAgent(uint32_t track_id, MediaTime start, MediaTime end);
  void TrimByDriver(uint32_t track_id, MediaTime end);
  void SetStreaming(bool streaming);
  void RaiseError(ElementError error);

  [[nodiscard]] ElementSnapshot Snapshot() const;
  [[nodiscard]] std::vector<BufferedRange> Buffered(uint32_t track_id) const;
  [[nodiscard]] std::vector<FakeCommand> TakeCommands();
  [[nodiscard]] size_t PendingOperations() const { return pending_.size(); }
  [[nodiscard]] const OpenRequest& Request() const { return request_; }
  [[nodiscard]] const Timeline& AppliedTimeline() const { return timeline_; }
  [[nodiscard]] bool Closed() const { return closed_; }
  [[nodiscard]] const std::vector<std::string>& Violations() const {
    return violations_;
  }

  std::set<std::string> unsupported_types;
  bool supports_change_type = true;
  bool playback_allowed = true;
  bool fail_next_append = false;
  std::map<uint32_t, size_t> quota_bytes;
  uint64_t total_video_frames = 0;
  uint64_t dropped_video_frames = 0;
  uint64_t corrupted_video_frames = 0;
  int32_t display_width = 0;
  int32_t display_height = 0;
  int32_t video_height = 0;

 private:
  class Driver;
  struct Pending {
    uint64_t operation = 0;
    uint32_t track_id = 0;
    bool append = false;
    bool aborted = false;
    SharedBytes bytes;
    MediaTime start = MediaTime::Unknown();
    MediaTime end = MediaTime::Unknown();
  };

  void Record(FakeCommand command);
  void Open(OpenRequest request, MediaSourceClient* client);
  void SetTimeline(const Timeline& timeline);
  void Append(uint64_t operation, uint32_t track_id, SharedBytes bytes);
  void Remove(uint64_t operation, uint32_t track_id, MediaTime start,
              MediaTime end);
  void Reset(SeekTicket epoch, std::optional<MediaTime> position);
  void SetCurrentTime(MediaTime position);
  void SetPlaybackRate(double rate);
  void EndOfStream();
  void Close();
  OperationOutcome SettleAppend(const Pending& pending,
                                std::vector<FakeSegment>& segments);
  void CheckOperation(uint64_t operation, uint32_t track_id);
  void Refresh();
  [[nodiscard]] bool StreamEnded() const;
  [[nodiscard]] MediaTime HighestEnd() const;
  [[nodiscard]] MediaTime PlayableEnd() const;
  [[nodiscard]] ElementReadyState ReadyState() const;
  [[nodiscard]] bool Advancing() const;
  [[nodiscard]] bool Ended() const;

  absl::Duration* clock_;
  std::function<void()> on_command_;
  MediaSourceClient* client_ = nullptr;
  OpenRequest request_;
  Timeline timeline_;
  std::optional<Timeline> pending_timeline_;
  bool opened_ = false;
  bool closed_ = false;
  bool end_requested_ = false;
  bool seeking_ = false;
  SeekTicket epoch_ = 0;
  MediaTime current_time_ = MediaTime::Zero();
  double rate_ = 0.0;
  uint64_t last_operation_ = 0;
  std::deque<Pending> pending_;
  std::map<uint32_t, std::vector<FakeSegment>> stored_;
  std::vector<FakeCommand> commands_;
  std::vector<std::string> violations_;
};

}

#endif
