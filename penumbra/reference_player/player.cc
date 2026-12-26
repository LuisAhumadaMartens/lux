#include "penumbra/reference_player/player.h"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "penumbra/interface/callback_dispatcher.h"
#include "penumbra/interface/components.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/drop_attribution.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/encryption_info.h"
#include "penumbra/interface/evidence.h"
#include "penumbra/interface/evidence_records.h"
#include "penumbra/interface/interface.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/interface/task_runner.h"
#include "penumbra/reference_player/audio_continuity.h"
#include "penumbra/reference_player/audio_converter_provider.h"
#include "penumbra/reference_player/audio_ring.h"
#include "penumbra/reference_player/decoder_chain.h"
#include "penumbra/reference_player/frame_stamp.h"
#include "penumbra/reference_player/media_clock.h"
#include "penumbra/reference_player/presentation_controller.h"
#include "penumbra/reference_player/video_frame_selector.h"

namespace penumbra {
namespace {

constexpr int64_t kLatencyChangeThresholdMicros = 1'000;
constexpr int32_t kMaxLatenessPercent = 1000;
constexpr int32_t kMaxAudioOffsetMs = 10'000;
constexpr int64_t kPollIntervalMilliseconds = 10;
constexpr int64_t kRingSeconds = 6;
constexpr int64_t kSinkSilenceMicros = 2'000'000;
constexpr int64_t kMaxLeadInMicroseconds = 60'000'000;
constexpr size_t kLeadInBlockFrames = 1024;
constexpr int64_t kLeadInQueuesPerSecond = 2;
constexpr int64_t kUnknownFrameDurationMicros = 100'000;

int64_t MonotonicMicros() {
  return std::chrono::duration_cast<std::chrono::microseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

std::string CapabilityMimeType(const StreamInfo& stream) {
  std::string_view media_type;
  if (stream.type() == StreamType::kVideo) {
    media_type = "video/mp4";
  } else if (stream.codec == CodecId::kMp3) {
    media_type = "audio/mpeg";
  } else {
    media_type = "audio/mp4";
  }
  return absl::StrCat(media_type, "; codecs=\"", stream.codec_string, "\"");
}

struct DropTally {
  uint64_t frames_due = 0;
  uint64_t decode_late = 0;
  uint64_t present_late = 0;
};

struct StagedFrame {
  DecodedVideoFrame frame;
  bool decode_late = false;
};

struct PendingVideoInfo {
  MediaTime from = MediaTime::Unknown();
  VideoInfo info;
};

class DropObserver final : public DecoderChainObserver {
 public:
  explicit DropObserver(std::shared_ptr<std::atomic<int32_t>> overload_height)
      : overload_height_(std::move(overload_height)) {}

  void OnFallback(const DecoderFallbackEvent& event) override {
    static_cast<void>(event);
  }

  void OnDropTrigger(const DropTriggerEvent& event) override {
    if (event.coded_height <= 0) {
      return;
    }
    int32_t held = overload_height_->load(std::memory_order_relaxed);
    while ((held <= 0 || event.coded_height < held) &&
           !overload_height_->compare_exchange_weak(
               held, event.coded_height, std::memory_order_relaxed)) {
    }
  }

 private:
  std::shared_ptr<std::atomic<int32_t>> overload_height_;
};

class FrameQueue final : public VideoFrameSource {
 public:
  static constexpr size_t kCapacity = 16;

  struct Recording {
    std::shared_ptr<EvidenceRecorder> recorder;
    std::shared_ptr<MediaClock> clock;
    std::function<int64_t()> monotonic_micros;
    uint32_t track_id = 0;
    std::function<void()> consumed;
  };

  FrameQueue(int32_t lateness_percent, Recording recording)
      : slots_(kCapacity),
        selection_frames_(kCapacity),
        selection_tickets_(kCapacity),
        selector_(lateness_percent),
        lateness_percent_(std::max(lateness_percent, 0)),
        recording_(std::move(recording)) {
    if (recording_.clock == nullptr || !recording_.monotonic_micros) {
      recording_.recorder.reset();
    }
  }

  [[nodiscard]] bool Push(DecodedVideoFrame frame, SeekTicket ticket,
                          bool decode_late) {
    const std::scoped_lock lock(mutex_);
    if (head_ - tail_ == kCapacity) {
      return false;
    }
    if (first_position_.is_finite() && !first_queued_us_.has_value() &&
        Covers(frame, first_position_)) {
      first_queued_us_ = recording_.monotonic_micros();
    }
    Slot& slot = slots_[head_ % kCapacity];
    slot.frame = std::move(frame);
    slot.ticket = ticket;
    slot.decode_late = decode_late;
    ++head_;
    return true;
  }

  [[nodiscard]] bool IsHoldingFirstFrame(int64_t monotonic_us) const {
    const std::scoped_lock lock(mutex_);
    return HoldingFirstFrame(monotonic_us);
  }

  size_t ExpireLate(MediaTime time, int64_t monotonic_us) {
    if (!time.is_finite() || SinkIsPolling(monotonic_us)) {
      return 0;
    }
    size_t expired = 0;
    {
      const std::scoped_lock lock(mutex_);
      while (tail_ < head_ && IsLate(slots_[tail_ % kCapacity].frame, time) &&
             !(HoldingFirstFrame(monotonic_us) &&
               Covers(slots_[tail_ % kCapacity].frame, first_position_))) {
        Slot& slot = slots_[tail_ % kCapacity];
        RecordDropped(slot.frame, slot.ticket, VideoDropReason::kLate);
        TallyDrop(slot.decode_late);
        Release(slot);
        ++tail_;
        ++expired;
      }
    }
    expired_frames_.fetch_add(expired, std::memory_order_relaxed);
    return expired;
  }

  std::optional<DecodedVideoFrame> TakeDueFrame(
      MediaTime time) noexcept override {
    return Take(time, false);
  }

  std::optional<DecodedVideoFrame> TakeDueFrameAtCurrentTime(
      MediaTime fallback) noexcept override {
    return Take(fallback, true);
  }

  std::optional<DecodedVideoFrame> TakeDueFrameAhead(
      TimeDelta lead, MediaTime fallback) noexcept override {
    const int64_t lead_us = lead.is_finite()
                                ? std::clamp(lead.InMicroseconds(), int64_t{0},
                                             kMaxPresentationLeadUs)
                                : 0;
    return Take(fallback, true, lead_us);
  }

  void OnFrameRefused(const DecodedVideoFrame& frame) noexcept override {
    present_late_.fetch_add(1, std::memory_order_relaxed);
    RecordDropped(frame, taken_ticket_.load(std::memory_order_relaxed),
                  VideoDropReason::kRefused);
  }

  [[nodiscard]] DropTally DrainDropTally() {
    return DropTally{
        .frames_due = frames_due_.exchange(0, std::memory_order_relaxed),
        .decode_late = decode_late_.exchange(0, std::memory_order_relaxed),
        .present_late = present_late_.exchange(0, std::memory_order_relaxed)};
  }

  [[nodiscard]] MediaTime TakenUntil() const {
    const int64_t value = taken_until_us_.load(std::memory_order_relaxed);
    return value == kNothingTaken ? MediaTime::Unknown()
                                  : MediaTime::FromMicroseconds(value);
  }

  [[nodiscard]] size_t Size() const {
    const std::scoped_lock lock(mutex_);
    return head_ - tail_;
  }

  void Clear(MediaTime first_position) {
    {
      const std::scoped_lock lock(mutex_);
      while (tail_ < head_) {
        Release(slots_[tail_ % kCapacity]);
        ++tail_;
      }
      first_position_ = first_position;
      first_queued_us_.reset();
    }
    dropped_frames_.store(0, std::memory_order_relaxed);
    expired_frames_.store(0, std::memory_order_relaxed);
    frames_due_.store(0, std::memory_order_relaxed);
    decode_late_.store(0, std::memory_order_relaxed);
    present_late_.store(0, std::memory_order_relaxed);
    taken_until_us_.store(kNothingTaken, std::memory_order_relaxed);
    polled_us_.store(kNothingTaken, std::memory_order_relaxed);
  }

  [[nodiscard]] uint64_t DroppedFrames() const {
    return dropped_frames_.load(std::memory_order_relaxed) +
           expired_frames_.load(std::memory_order_relaxed);
  }

  void MarkProtected() noexcept {
    protected_.store(true, std::memory_order_release);
  }

  [[nodiscard]] bool HoldsProtectedFrames() const noexcept override {
    return protected_.load(std::memory_order_acquire);
  }

 private:
  static constexpr int64_t kNothingTaken = std::numeric_limits<int64_t>::min();
  static constexpr int64_t kMaxPresentationLeadUs = 1'000'000;

  struct Slot {
    DecodedVideoFrame frame;
    SeekTicket ticket = 0;
    bool decode_late = false;
  };

  static void Release(Slot& slot) noexcept {
    slot.frame = DecodedVideoFrame();
    slot.ticket = 0;
    slot.decode_late = false;
  }

  void TallyDrop(bool decode_late) noexcept {
    frames_due_.fetch_add(1, std::memory_order_relaxed);
    (decode_late ? decode_late_ : present_late_)
        .fetch_add(1, std::memory_order_relaxed);
  }

  void TallyTaken(uint64_t dropped, size_t passed_over,
                  uint64_t presented) noexcept {
    uint64_t decode_late = 0;
    for (size_t index = 0; index < passed_over; ++index) {
      if (slots_[(tail_ + index) % kCapacity].decode_late) {
        ++decode_late;
      }
    }
    decode_late = std::min(decode_late, dropped);
    frames_due_.fetch_add(dropped + presented, std::memory_order_relaxed);
    decode_late_.fetch_add(decode_late, std::memory_order_relaxed);
    present_late_.fetch_add(dropped - decode_late, std::memory_order_relaxed);
  }

  std::optional<DecodedVideoFrame> Take(MediaTime time, bool use_clock,
                                        int64_t lead_us = 0) noexcept {
    bool consumed = false;
    std::optional<DecodedVideoFrame> frame;
    {
      const std::scoped_lock lock(mutex_);
      const auto now_us = TryMonotonicMicros();
      if (!now_us.has_value()) {
        return std::nullopt;
      }
      polled_us_.store(*now_us, std::memory_order_relaxed);
      if (use_clock && head_ != tail_ && recording_.clock != nullptr) {
        time = recording_.clock->EstimateAt(*now_us + lead_us);
      }
      frame = TakeLocked(time, consumed);
    }
    if (consumed) {
      NotifyConsumed();
    }
    return frame;
  }

  std::optional<DecodedVideoFrame> TakeLocked(MediaTime time,
                                              bool& consumed) noexcept {
    const size_t count = std::min(head_ - tail_, kCapacity);
    if (count == 0) {
      return std::nullopt;
    }
    for (size_t index = 0; index < count; ++index) {
      const Slot& slot = slots_[(tail_ + index) % kCapacity];
      selection_frames_[index] = slot.frame;
      selection_tickets_[index] = slot.ticket;
    }
    VideoFrameSelection selection;
    const std::optional<size_t> first = FirstFrameIndex(count, time);
    if (first.has_value()) {
      selection.frame_index = first;
      selection.dropped_frames = *first;
    } else {
      selection = selector_.Select({selection_frames_.data(), count}, time);
    }
    std::optional<DecodedVideoFrame> result;
    size_t leaving = selection.dropped_frames;
    TallyTaken(
        selection.dropped_frames,
        selection.frame_index.has_value() ? *selection.frame_index : leaving,
        selection.frame_index.has_value() ? 1 : 0);
    if (selection.frame_index.has_value()) {
      const size_t selected = *selection.frame_index;
      result = std::move(selection_frames_[selected]);
      const SeekTicket ticket = selection_tickets_[selected];
      first_position_ = MediaTime::Unknown();
      first_queued_us_.reset();
      taken_ticket_.store(ticket, std::memory_order_relaxed);
      RecordTaken(*result);
      RecordPassedOver(selected);
      RecordPresented(*result, ticket);
      leaving = selected + 1;
    } else if (leaving > 0) {
      RecordPassedOver(leaving);
    }
    dropped_frames_.fetch_add(selection.dropped_frames,
                              std::memory_order_relaxed);
    for (size_t index = 0; index < leaving; ++index) {
      Release(slots_[tail_ % kCapacity]);
      ++tail_;
    }
    for (size_t index = 0; index < count; ++index) {
      selection_frames_[index] = DecodedVideoFrame();
    }
    consumed = leaving > 0;
    return result;
  }

  void NotifyConsumed() const noexcept {
    if (recording_.consumed) {
#ifndef __EMSCRIPTEN__
      try {
        recording_.consumed();
      } catch (...) {
        return;
      }
#else
      recording_.consumed();
#endif
    }
  }

  [[nodiscard]] static bool Covers(const DecodedVideoFrame& frame,
                                   MediaTime position) {
    if (!frame.presentation_time.is_finite() ||
        frame.presentation_time > position) {
      return false;
    }
    if (frame.duration.is_finite() && frame.duration > TimeDelta::Zero()) {
      return position < frame.presentation_time + frame.duration;
    }
    return true;
  }

  [[nodiscard]] std::optional<size_t> FirstFrameIndex(size_t count,
                                                      MediaTime time) const {
    if (!first_queued_us_.has_value() || !time.is_finite()) {
      return std::nullopt;
    }
    std::optional<size_t> found;
    for (size_t index = 0; index < count; ++index) {
      const DecodedVideoFrame& frame = selection_frames_[index];
      if (frame.presentation_time <= time && Covers(frame, first_position_) &&
          (!found.has_value() || selection_frames_[*found].presentation_time <
                                     frame.presentation_time)) {
        found = index;
      }
    }
    return found;
  }

  [[nodiscard]] bool HoldingFirstFrame(int64_t monotonic_us) const {
    return first_queued_us_.has_value() &&
           monotonic_us - *first_queued_us_ < kSinkSilenceMicros;
  }

  [[nodiscard]] bool SinkIsPolling(int64_t monotonic_us) const {
    const int64_t polled = polled_us_.load(std::memory_order_relaxed);
    return polled != kNothingTaken &&
           monotonic_us - polled <= kSinkSilenceMicros;
  }

  [[nodiscard]] std::optional<int64_t> TryMonotonicMicros() const noexcept {
#ifndef __EMSCRIPTEN__
    try {
      return recording_.monotonic_micros();
    } catch (...) {
      return std::nullopt;
    }
#else
    return recording_.monotonic_micros();
#endif
  }

  [[nodiscard]] MediaTime ClockNow() const noexcept {
    const auto now_us = TryMonotonicMicros();
    return now_us.has_value() ? recording_.clock->EstimateAt(*now_us)
                              : MediaTime::Unknown();
  }

  void RecordPresented(const DecodedVideoFrame& frame,
                       SeekTicket ticket) const noexcept {
    if (recording_.recorder == nullptr) {
      return;
    }
    recording_.recorder->Record(VideoPresentedEvidence(
        ticket, recording_.track_id, frame.presentation_time, frame.duration,
        ClockNow(), ReadFrameStamp(frame)));
  }

  void RecordDropped(const DecodedVideoFrame& frame, SeekTicket ticket,
                     VideoDropReason reason) const noexcept {
    if (recording_.recorder == nullptr) {
      return;
    }
    recording_.recorder->Record(VideoDroppedEvidence(
        ticket, recording_.track_id, reason, frame.presentation_time,
        frame.duration, ClockNow(), ReadFrameStamp(frame)));
  }

  void RecordPassedOver(size_t count) const noexcept {
    if (recording_.recorder == nullptr) {
      return;
    }
    for (size_t index = 0; index < count; ++index) {
      RecordDropped(selection_frames_[index], selection_tickets_[index],
                    VideoDropReason::kLate);
    }
  }

  void RecordTaken(const DecodedVideoFrame& frame) {
    if (!frame.presentation_time.is_finite()) {
      return;
    }
    const int64_t duration_us =
        frame.duration.is_finite() && frame.duration > TimeDelta::Zero()
            ? frame.duration.InMicroseconds()
            : kUnknownFrameDurationMicros;
    const int64_t end_us =
        frame.presentation_time.InMicroseconds() + duration_us;
    int64_t current = taken_until_us_.load(std::memory_order_relaxed);
    while ((current == kNothingTaken || end_us > current) &&
           !taken_until_us_.compare_exchange_weak(current, end_us,
                                                  std::memory_order_relaxed)) {
    }
  }

  [[nodiscard]] bool IsLate(const DecodedVideoFrame& frame,
                            MediaTime time) const {
    if (!frame.presentation_time.is_finite()) {
      return false;
    }
    const int64_t start_us = frame.presentation_time.InMicroseconds();
    const int64_t duration_us =
        frame.duration.is_finite() && frame.duration > TimeDelta::Zero()
            ? frame.duration.InMicroseconds()
            : kUnknownFrameDurationMicros;
    const int64_t lateness_us = time.InMicroseconds() - start_us;
    return static_cast<long double>(lateness_us) >
           static_cast<long double>(duration_us) * lateness_percent_ / 100.0L;
  }

  mutable std::mutex mutex_;
  std::vector<Slot> slots_;
  std::vector<DecodedVideoFrame> selection_frames_;
  std::vector<SeekTicket> selection_tickets_;
  size_t head_ = 0;
  size_t tail_ = 0;
  MediaTime first_position_ = MediaTime::Unknown();
  std::optional<int64_t> first_queued_us_;
  VideoFrameSelector selector_;
  int32_t lateness_percent_;
  Recording recording_;
  std::atomic<uint64_t> dropped_frames_{0};
  std::atomic<uint64_t> expired_frames_{0};
  std::atomic<bool> protected_{false};
  std::atomic<uint64_t> frames_due_{0};
  std::atomic<uint64_t> decode_late_{0};
  std::atomic<uint64_t> present_late_{0};
  std::atomic<int64_t> taken_until_us_{kNothingTaken};
  std::atomic<int64_t> polled_us_{kNothingTaken};
  std::atomic<SeekTicket> taken_ticket_{0};
};

class PlayerCore final : public Player,
                         public std::enable_shared_from_this<PlayerCore> {
 public:
  PlayerCore(PlayerConfig config, std::shared_ptr<PlayerCallbacks> callbacks,
             Port& port, std::shared_ptr<ControlTaskRunner> control,
             std::function<int64_t()> monotonic_micros,
             ReferencePlayerOptions options)
      : config_(std::move(config)),
        callbacks_(std::move(callbacks)),
        port_(port),
        control_(std::move(control)),
        ticket_(config_.initial_ticket),
        monotonic_micros_(monotonic_micros ? std::move(monotonic_micros)
                                           : MonotonicMicros),
        options_(std::move(options)) {}

  absl::Status Initialise();
  absl::Status WriteSamples(SeekTicket ticket, uint32_t track_id,
                            std::span<const EncodedSample> samples) override;
  absl::Status WriteFragment(SeekTicket ticket, uint32_t requested_track,
                             const MediaFragment& fragment) override;
  absl::Status EndOfStream(SeekTicket ticket, uint32_t track_id) override;
  absl::Status Seek(SeekTicket ticket, MediaTime position) override;
  absl::Status Flush(SeekTicket ticket) override;
  absl::Status SetPlaybackRate(double rate) override;
  absl::Status SetPreservesPitch(bool preserves_pitch) override;
  absl::Status SetDisplaySettings(const DisplaySettings& display) override;
  absl::Status SetVolume(double volume) override;
  absl::Status SetBounds(uint32_t track_id, OutputBounds bounds) override;
  absl::StatusOr<PlaybackSnapshot> GetSnapshot() const override;
  absl::StatusOr<std::optional<DecodedVideoFrame>> GetCurrentFrame(
      uint32_t track_id) const override;
  absl::Status Stop() override;
  absl::Status InjectError(PortError error);

 private:
  struct StagedAudio {
    std::vector<float> samples;
    size_t channels = 1;
    MediaTime start = MediaTime::Unknown();
    double microseconds_per_frame = 0.0;
    SeekTicket ticket = 0;
    bool silence = false;
  };

  struct Track {
    StreamConfig stream;
    std::unique_ptr<DecoderChain> decoder;
    std::unique_ptr<VideoSink> video_sink;
    std::unique_ptr<AudioSink> audio_sink;
    std::shared_ptr<FrameQueue> frames;
    std::shared_ptr<AudioRing> audio;
    AudioContinuity continuity;
    MediaTime decoded_audio_end = MediaTime::Unknown();
    bool granted = false;
    size_t grant_max = 0;
    bool needs_data_pending = false;
    bool ended = false;
    bool drained = false;
    bool eos_notified = false;
    std::deque<StagedFrame> staged_frames;
    std::deque<StagedAudio> staged_audio;
    std::deque<PendingVideoInfo> pending_video_info;
    bool video_info_unsettled = false;
    MediaTime output_end = MediaTime::Unknown();
    MediaTime discard_before = MediaTime::Unknown();
    std::optional<DecodedVideoFrame> current_frame;
    MediaTime first_presentation = MediaTime::Unknown();
    bool lead_in_planned = false;
    MediaTime lead_in_next = MediaTime::Unknown();
    MediaTime lead_in_end = MediaTime::Unknown();
  };

  class DecoderReceiver final : public DecoderCallbacks {
   public:
    DecoderReceiver(std::weak_ptr<PlayerCore> player, uint32_t track_id)
        : player_(std::move(player)), track_id_(track_id) {}
    absl::Status OnDecoded(DecoderEvent event) override;

   private:
    std::weak_ptr<PlayerCore> player_;
    uint32_t track_id_;
  };

  absl::Status Check() const;
  Track* Find(uint32_t track_id);
  const Track* Find(uint32_t track_id) const;
  absl::Status Deliver(PlayerEvent event);
  void OnDecoderEvent(uint32_t track_id, DecoderEvent event);
  static void HandleNeedsData(Track& track, const NeedsData& needs);
  void HandleVideoFrame(Track& track, DecodedVideoFrame frame);
  void HandleAudioBuffer(Track& track, const DecodedAudioBuffer& buffer);
  struct AudioSpan {
    MediaTime start = MediaTime::Unknown();
    int64_t duration_us = 0;
    double exact_duration_us = 0.0;
    int32_t sample_rate = 0;
    double microseconds_per_frame = 0.0;
  };
  void StageConverted(Track& track, const ConvertedAudioBlock& block,
                      const AudioSpan& fallback) const;
  bool FinishAudio(Track& track, AudioDrainMode mode);
  void StageAudio(Track& track, std::span<const float> samples,
                  const AudioSpan& span, size_t channels) const;
  void FlushStaging(Track& track) const;
  void FlushVideoStaging(Track& track) const;
  void FlushAudioStaging(Track& track) const;
  [[nodiscard]] bool PlanLeadIn(Track& track) const;
  [[nodiscard]] bool FlushLeadIn(Track& track) const;
  [[nodiscard]] static bool HasStagedOutput(const Track& track);
  [[nodiscard]] StreamOutputLevel LevelFor(const Track& track, MediaTime now,
                                           bool audible) const;
  [[nodiscard]] bool RateIsAudible() const;
  [[nodiscard]] bool Grantable(const Track& track) const;
  void TryGrant(Track& track);
  void Update();
  void OnOutputConsumed();
  std::function<void()> ConsumptionNotifier();
  void ApplyDecision(PresentationDecision decision, int64_t now_us);
  static void FeedDropAttribution(Track& track, int64_t now_us);
  void RestartDropWindows() const;
  void SchedulePoll();
  void PollOutput();
  void RecordClock(int64_t now_us) const;
  void RecordState(const StateChanged& state, int64_t now_us) const;
  void RefreshAudioClock() const;
  [[nodiscard]] bool WaitingForAudioStart(const Track* master) const;
  void RefreshUnderrunRecording() const;
  void ReleaseAudioClock(int64_t now_us, bool resume) const;
  void FeedAudioClock(const Track& master, const AudioReadRecord& record,
                      int64_t now_us) const;
  [[nodiscard]] const Track* AudioMaster() const;
  absl::Status InitialiseTrack(StreamConfig& stream);
  [[nodiscard]] bool HoldsProtectedTrack() const;
  void HoldProtectedSamples();
  [[nodiscard]] DisplaySettings SinkDisplay(bool joining_protected) const;
  void ApplyDisplaySettings();
  absl::Status InitialiseDecoders();
  absl::Status InitialiseController();
  [[nodiscard]] StreamFlowLimits LimitsFor(StreamType type) const;
  absl::Status ValidateSample(const Track& track,
                              const EncodedSample& sample) const;
  void ResetGeneration(SeekTicket ticket, MediaTime position, bool is_seek);
  static void QueueVideoInfo(Track& track,
                             std::span<const EncodedSample> samples);
  static void ApplyDueVideoInfo(Track& track, MediaTime now);

  PlayerConfig config_;
  std::shared_ptr<PlayerCallbacks> callbacks_;
  std::reference_wrapper<Port> port_;
  std::shared_ptr<ControlTaskRunner> control_;
  std::vector<Track> tracks_;
  SeekTicket ticket_;
  std::function<int64_t()> monotonic_micros_;
  ReferencePlayerOptions options_;
  double rate_ = 1.0;
  MediaTime generation_position_ = MediaTime::Unknown();
  double volume_ = 1.0;
  bool stopped_ = false;
  bool holds_protected_samples_ = false;
  std::optional<PresentationController> controller_;
  std::vector<uint32_t> grantable_;
  bool clock_running_ = false;
  PlaybackSnapshot snapshot_;
  std::shared_ptr<MediaClock> clock_ = std::make_shared<MediaClock>();
  mutable uint64_t audio_record_sequence_ = 0;
  mutable bool audio_engaged_ = false;
  mutable bool audio_stalled_ = false;
  mutable bool audio_start_held_ = false;
  mutable TimeDelta audio_latency_ = TimeDelta::Unknown();
  mutable TimeDelta recorded_latency_ = TimeDelta::Unknown();
  bool poll_scheduled_ = false;
  std::shared_ptr<std::atomic<int32_t>> overload_height_ =
      std::make_shared<std::atomic<int32_t>>(0);
  ReferenceAudioConverterProvider* audio_converter_ = nullptr;
};

absl::Status PlayerCore::Check() const {
  assert(control_->RunsTasksInCurrentSequence());
  return stopped_ ? absl::FailedPreconditionError("player is stopped")
                  : absl::OkStatus();
}

PlayerCore::Track* PlayerCore::Find(uint32_t track_id) {
  const auto it = std::ranges::find_if(tracks_, [track_id](const Track& track) {
    return track.stream.info.track_id == track_id;
  });
  return it == tracks_.end() ? nullptr : &*it;
}

const PlayerCore::Track* PlayerCore::Find(uint32_t track_id) const {
  const auto it = std::ranges::find_if(tracks_, [track_id](const Track& track) {
    return track.stream.info.track_id == track_id;
  });
  return it == tracks_.end() ? nullptr : &*it;
}

absl::Status PlayerCore::Deliver(PlayerEvent event) {
  return control_->PostTask(
      [weak = weak_from_this(), event = std::move(event)]() mutable {
        auto player = weak.lock();
        if (player == nullptr || player->stopped_ ||
            event.ticket != player->ticket_ || player->callbacks_ == nullptr) {
          return;
        }
        CallbackScope const scope;
        static_cast<void>(player->callbacks_->OnEvent(std::move(event)));
      },
      absl::ZeroDuration());
}

absl::Status PlayerCore::DecoderReceiver::OnDecoded(DecoderEvent event) {
  auto player = player_.lock();
  if (player == nullptr) {
    return absl::OkStatus();
  }
  return player->control_->PostTask(
      [weak = player_, track_id = track_id_,
       event = std::move(event)]() mutable {
        if (auto current = weak.lock()) {
          current->OnDecoderEvent(track_id, std::move(event));
        }
      },
      absl::ZeroDuration());
}

void PlayerCore::OnDecoderEvent(uint32_t track_id, DecoderEvent event) {
  if (stopped_ || event.ticket != ticket_) {
    return;
  }
  Track* track = Find(track_id);
  if (track == nullptr) {
    return;
  }
  if (const auto* needs = std::get_if<NeedsData>(&event.detail)) {
    HandleNeedsData(*track, *needs);
  } else if (auto* frame = std::get_if<DecodedVideoFrame>(&event.detail)) {
    HandleVideoFrame(*track, std::move(*frame));
  } else if (auto* audio = std::get_if<DecodedAudioBuffer>(&event.detail)) {
    HandleAudioBuffer(*track, *audio);
  } else if (const auto* state = std::get_if<StateChanged>(&event.detail)) {
    if (state->state == PlayerState::kEndOfStream) {
      FinishAudio(*track, AudioDrainMode::kEndOfStream);
      track->drained = true;
    }
  } else if (const auto* error = std::get_if<PortError>(&event.detail)) {
    static_cast<void>(Deliver({.ticket = ticket_, .detail = *error}));
    return;
  }
  Update();
}

void PlayerCore::HandleNeedsData(Track& track, const NeedsData& needs) {
  if (track.ended || track.granted || needs.max_samples == 0) {
    return;
  }
  track.needs_data_pending = true;
  track.grant_max = needs.max_samples;
}

bool PlayerCore::Grantable(const Track& track) const {
  return std::ranges::find(grantable_, track.stream.info.track_id) !=
         grantable_.end();
}

void PlayerCore::TryGrant(Track& track) {
  if (track.ended || track.granted || !track.needs_data_pending ||
      !Grantable(track)) {
    return;
  }
  track.needs_data_pending = false;
  track.granted = true;
  static_cast<void>(
      Deliver({.ticket = ticket_,
               .detail = NeedsData{.track_id = track.stream.info.track_id,
                                   .max_samples = track.grant_max}}));
}

void PlayerCore::FlushStaging(Track& track) const {
  if (track.frames != nullptr) {
    FlushVideoStaging(track);
  } else if (track.audio != nullptr) {
    FlushAudioStaging(track);
  }
}

void PlayerCore::FlushVideoStaging(Track& track) const {
  while (!track.staged_frames.empty() &&
         track.frames->Size() < FrameQueue::kCapacity) {
    StagedFrame& staged = track.staged_frames.front();
    if (!track.frames->Push(std::move(staged.frame), ticket_,
                            staged.decode_late)) {
      return;
    }
    track.staged_frames.pop_front();
  }
}

bool PlayerCore::PlanLeadIn(Track& track) const {
  const auto video = std::ranges::find_if(tracks_, [](const Track& other) {
    return other.frames != nullptr && other.decoder != nullptr;
  });
  if (video == tracks_.end()) {
    return true;
  }
  MediaTime from = video->first_presentation;
  if (!from.is_finite()) {
    return video->drained;
  }
  if (generation_position_.is_finite()) {
    from = std::max(from, generation_position_);
  }
  const MediaTime until = track.staged_audio.front().start;
  if (!until.is_finite()) {
    return true;
  }
  const int64_t gap_us = (until - from).InMicroseconds();
  if (gap_us > AudioContinuity::kToleranceMicroseconds &&
      gap_us <= kMaxLeadInMicroseconds) {
    track.lead_in_next = from;
    track.lead_in_end = until;
  }
  return true;
}

bool PlayerCore::FlushLeadIn(Track& track) const {
  if (!track.lead_in_planned) {
    if (!PlanLeadIn(track)) {
      return false;
    }
    track.lead_in_planned = true;
  }
  const StagedAudio& first = track.staged_audio.front();
  const int32_t sample_rate = track.audio->SampleRate();
  const double microseconds_per_frame =
      RateIsAudible() && sample_rate > 0
          ? rate_ * 1'000'000.0 / static_cast<double>(sample_rate)
          : first.microseconds_per_frame;
  while (track.lead_in_next.is_finite() && microseconds_per_frame > 0.0) {
    const double remaining = std::round(
        static_cast<double>(
            (track.lead_in_end - track.lead_in_next).InMicroseconds()) /
        microseconds_per_frame);
    if (!(remaining > 0.0)) {
      break;
    }
    const size_t buffered = track.audio->BufferedFrames();
    const size_t limit =
        std::min(track.audio->CapacityFrames(),
                 static_cast<size_t>(sample_rate / kLeadInQueuesPerSecond));
    const size_t room = limit > buffered ? limit - buffered : 0;
    const auto wanted = static_cast<size_t>(std::min(
        remaining, static_cast<double>(std::min(room, kLeadInBlockFrames))));
    if (wanted == 0) {
      return false;
    }
    const std::vector<float> silence(wanted * first.channels, 0.0F);
    const size_t accepted =
        track.audio->Push(silence, track.lead_in_next, microseconds_per_frame,
                          first.ticket, true);
    if (accepted == 0) {
      return false;
    }
    track.lead_in_next =
        track.lead_in_next +
        TimeDelta::FromMicroseconds(static_cast<int64_t>(std::llround(
            static_cast<double>(accepted) * microseconds_per_frame)));
  }
  track.lead_in_next = MediaTime::Unknown();
  return true;
}

void PlayerCore::FlushAudioStaging(Track& track) const {
  if (track.staged_audio.empty() || !FlushLeadIn(track)) {
    return;
  }
  while (!track.staged_audio.empty()) {
    StagedAudio& block = track.staged_audio.front();
    const size_t frames = block.samples.size() / block.channels;
    const size_t buffered = track.audio->BufferedFrames();
    const size_t capacity = track.audio->CapacityFrames();
    const size_t room = capacity > buffered ? capacity - buffered : 0;
    if (room == 0) {
      return;
    }
    const size_t wanted = std::min(room, frames);
    const size_t accepted = track.audio->Push(
        {block.samples.data(), wanted * block.channels}, block.start,
        block.microseconds_per_frame, block.ticket, block.silence);
    if (accepted == 0) {
      return;
    }
    if (accepted >= frames) {
      track.staged_audio.pop_front();
      continue;
    }
    block.samples.erase(block.samples.begin(),
                        block.samples.begin() + static_cast<std::ptrdiff_t>(
                                                    accepted * block.channels));
    if (block.start.is_finite()) {
      block.start =
          block.start +
          TimeDelta::FromMicroseconds(static_cast<int64_t>(std::llround(
              static_cast<double>(accepted) * block.microseconds_per_frame)));
    }
  }
}

bool PlayerCore::HasStagedOutput(const Track& track) {
  return !track.staged_frames.empty() || !track.staged_audio.empty();
}

bool PlayerCore::RateIsAudible() const {
  return rate_ >= config_.minimum_audible_rate &&
         rate_ <= config_.maximum_audible_rate;
}

StreamOutputLevel PlayerCore::LevelFor(const Track& track, MediaTime now,
                                       bool audible) const {
  StreamOutputLevel level;
  level.input_ended = track.ended;
  level.drained = track.drained;
  if (track.frames != nullptr) {
    level.units = track.staged_frames.size() + track.frames->Size();
    const MediaTime taken_until = track.frames->TakenUntil();
    if (taken_until.is_finite() && now.is_finite() && taken_until > now) {
      ++level.units;
    }
  } else if (track.audio != nullptr) {
    level.underrun = audible && track.audio->Starved();
    if (level.drained && options_.has_pending_audio) {
      level.units = options_.has_pending_audio() ? 1U : 0U;
    }
  }
  if (track.output_end.is_finite() && now.is_finite() &&
      track.output_end > now) {
    level.buffered = track.output_end - now;
  }
  return level;
}

void PlayerCore::Update() {
  if (stopped_ || !controller_.has_value()) {
    return;
  }
  RefreshAudioClock();
  const int64_t now_us = monotonic_micros_();
  const MediaTime now = clock_->Now(now_us);
  std::vector<StreamOutputLevel> levels;
  for (auto& track : tracks_) {
    if (track.decoder == nullptr) {
      continue;
    }
    if (track.frames != nullptr) {
      track.frames->ExpireLate(now, now_us);
      FeedDropAttribution(track, now_us);
    }
    ApplyDueVideoInfo(track, now);
    FlushStaging(track);
    levels.push_back(LevelFor(track, now, RateIsAudible()));
  }
  RefreshUnderrunRecording();
  ApplyDecision(controller_->Update(levels), now_us);
  if (clock_running_ ||
      std::ranges::any_of(tracks_, [now_us](const Track& track) {
        return HasStagedOutput(track) ||
               (track.frames != nullptr &&
                track.frames->IsHoldingFirstFrame(now_us));
      })) {
    SchedulePoll();
  }
}

void PlayerCore::FeedDropAttribution(Track& track, int64_t now_us) {
  if (track.decoder == nullptr) {
    return;
  }
  const DropTally tally = track.frames->DrainDropTally();
  const TimeDelta now = TimeDelta::FromMicroseconds(now_us);
  for (uint64_t count = 0; count < tally.frames_due; ++count) {
    track.decoder->RecordFrameDue(now);
  }
  for (uint64_t count = 0; count < tally.decode_late; ++count) {
    track.decoder->RecordDroppedFrame(DropCause::kDecodeLate, now);
  }
  for (uint64_t count = 0; count < tally.present_late; ++count) {
    track.decoder->RecordDroppedFrame(DropCause::kPresentLate, now);
  }
  track.decoder->PollDropTrigger(now);
}

void PlayerCore::RestartDropWindows() const {
  for (const auto& track : tracks_) {
    if (track.decoder != nullptr && track.frames != nullptr) {
      track.decoder->RestartDropWindow();
    }
  }
}

void PlayerCore::ApplyDecision(PresentationDecision decision, int64_t now_us) {
  for (const StateChanged& state : decision.events) {
    RecordState(state, now_us);
    static_cast<void>(Deliver({.ticket = ticket_, .detail = state}));
  }
  grantable_ = std::move(decision.grantable);
  if (decision.clock_running != clock_running_) {
    clock_running_ = decision.clock_running;
    if (!clock_running_) {
      audio_stalled_ = false;
    }
    audio_start_held_ = clock_running_ && RateIsAudible() &&
                        WaitingForAudioStart(AudioMaster());
    clock_->SetPaused(!clock_running_ || audio_start_held_, now_us);
    for (const Track& track : tracks_) {
      if (track.audio != nullptr) {
        track.audio->SetPaused(!clock_running_);
      }
    }
    RecordClock(now_us);
    RefreshAudioClock();
  }
  for (auto& track : tracks_) {
    TryGrant(track);
  }
}

void PlayerCore::RecordClock(int64_t now_us) const {
  if (config_.evidence == nullptr) {
    return;
  }
  const bool held = !clock_running_ || audio_stalled_ || audio_start_held_;
  config_.evidence->Record(
      ClockEvidence(ticket_, clock_->Now(now_us), held ? 0.0 : clock_->Rate()));
}

void PlayerCore::RecordState(const StateChanged& state, int64_t now_us) const {
  if (config_.evidence == nullptr) {
    return;
  }
  config_.evidence->Record(PlayerStateEvidence(
      ticket_, state.state, state.track_id, clock_->Now(now_us)));
}

void PlayerCore::SchedulePoll() {
  if (poll_scheduled_ || stopped_) {
    return;
  }
  poll_scheduled_ = true;
  static_cast<void>(control_->PostTask(
      [weak = weak_from_this()] {
        if (auto player = weak.lock()) {
          player->PollOutput();
        }
      },
      absl::Milliseconds(kPollIntervalMilliseconds)));
}

std::function<void()> PlayerCore::ConsumptionNotifier() {
  auto pending = std::make_shared<std::atomic<bool>>(false);
  return [control = control_, weak = weak_from_this(), pending] {
    if (pending->exchange(true, std::memory_order_acq_rel)) {
      return;
    }
    const absl::Status posted = control->PostTask(
        [weak, pending] {
          pending->store(false, std::memory_order_release);
          if (auto player = weak.lock()) {
            player->OnOutputConsumed();
          }
        },
        absl::ZeroDuration());
    if (!posted.ok()) {
      pending->store(false, std::memory_order_release);
    }
  };
}

void PlayerCore::OnOutputConsumed() { Update(); }

void PlayerCore::PollOutput() {
  poll_scheduled_ = false;
  Update();
}

const PlayerCore::Track* PlayerCore::AudioMaster() const {
  const auto it = std::ranges::find_if(
      tracks_, [](const Track& track) { return track.audio != nullptr; });
  return it == tracks_.end() ? nullptr : &*it;
}

bool PlayerCore::WaitingForAudioStart(const Track* master) const {
  return master != nullptr && options_.audio_awaiting_first_demand &&
         (!master->ended || master->audio->BufferedFrames() != 0) &&
         options_.audio_awaiting_first_demand();
}

void PlayerCore::RefreshAudioClock() const {
  const Track* master = AudioMaster();
  if (master == nullptr || master->audio == nullptr) {
    return;
  }
  const int64_t now_us = monotonic_micros_();
  const bool audible = clock_running_ && RateIsAudible();
  const AudioRing& ring = *master->audio;
  if (!audible || (master->ended && ring.BufferedFrames() == 0)) {
    ReleaseAudioClock(now_us, clock_running_);
    return;
  }
  const bool waiting = WaitingForAudioStart(master);
  const bool hold_changed = waiting != audio_start_held_;
  const AudioReadRecord record = ring.LatestRead();
  const bool new_read = record.sequence != audio_record_sequence_ &&
                        record.media_time.is_finite();
  if (hold_changed) {
    audio_start_held_ = waiting;
    const int64_t transition_us = !waiting && new_read && !audio_stalled_
                                      ? record.observed_at_us
                                      : now_us;
    clock_->SetPaused(waiting || audio_stalled_, transition_us);
  }
  if (waiting) {
    if (hold_changed) {
      RecordClock(now_us);
    }
    return;
  }
  if (new_read) {
    audio_record_sequence_ = record.sequence;
    FeedAudioClock(*master, record, now_us);
  } else if (ring.Starved() && !audio_stalled_) {
    clock_->SetPaused(true, now_us);
    audio_stalled_ = true;
    RefreshUnderrunRecording();
    RecordClock(now_us);
    return;
  }
  if (hold_changed) {
    RecordClock(now_us);
  }
}

void PlayerCore::RefreshUnderrunRecording() const {
  for (const Track& track : tracks_) {
    if (track.audio != nullptr) {
      track.audio->SetRecordsUnderruns(
          !audio_stalled_ && !(track.ended && track.staged_audio.empty()));
    }
  }
}

void PlayerCore::ReleaseAudioClock(int64_t now_us, bool resume) const {
  if (resume && (audio_stalled_ || audio_start_held_)) {
    clock_->SetPaused(false, now_us);
    audio_stalled_ = false;
    audio_start_held_ = false;
    RefreshUnderrunRecording();
    RecordClock(now_us);
  }
  audio_stalled_ = false;
  audio_start_held_ = false;
  if (audio_engaged_) {
    clock_->SetAudioActive(false, now_us);
    audio_engaged_ = false;
  }
}

void PlayerCore::FeedAudioClock(const Track& master,
                                const AudioReadRecord& record,
                                int64_t now_us) const {
  if (audio_stalled_) {
    clock_->SetPaused(false, now_us);
    audio_stalled_ = false;
    RefreshUnderrunRecording();
    RecordClock(now_us);
  }
  TimeDelta latency = TimeDelta::Unknown();
  if (master.audio_sink != nullptr) {
    const auto reported = master.audio_sink->GetOutputLatency();
    if (reported.ok()) {
      latency = *reported;
    }
  }
  const AudioClockUpdate update{
      .media_time = record.media_time,
      .output_latency = latency,
      .audio_offset = TimeDelta::FromMilliseconds(config_.sync.audio_offset_ms),
      .observed_at_us = record.observed_at_us};
  if (audio_engaged_ && master.audio_sink != nullptr) {
    clock_->SlewForAudioRead(update, now_us, record.media_rate, audio_latency_,
                             master.audio_sink->OutputLatencyIncludesQueue());
  }
  audio_latency_ = latency;
  if (latency.is_finite() && config_.evidence != nullptr &&
      (!recorded_latency_.is_finite() ||
       std::abs((latency - recorded_latency_).InMicroseconds()) >
           kLatencyChangeThresholdMicros)) {
    recorded_latency_ = latency;
    config_.evidence->Record(
        AudioLatencyEvidence(ticket_, master.stream.info.track_id, latency));
  }
  const bool jumped = clock_->UpdateAudio(update, now_us, record.media_rate);
  audio_engaged_ = true;
  if (jumped) {
    RecordClock(now_us);
  }
}

void PlayerCore::HandleVideoFrame(Track& track, DecodedVideoFrame frame) {
  ++snapshot_.frames.decoded;
  if (track.discard_before.is_finite() && frame.presentation_time.is_finite()) {
    const bool timed =
        frame.duration.is_finite() && frame.duration > TimeDelta::Zero();
    const MediaTime end = timed ? frame.presentation_time + frame.duration
                                : frame.presentation_time;
    if (timed ? end <= track.discard_before
              : frame.presentation_time < track.discard_before) {
      return;
    }
  }
  const TimeDelta duration =
      frame.duration.is_finite() && frame.duration > TimeDelta::Zero()
          ? frame.duration
          : TimeDelta::Zero();
  if (frame.presentation_time.is_finite()) {
    if (!track.first_presentation.is_finite()) {
      track.first_presentation = frame.presentation_time;
    }
    const MediaTime end = frame.presentation_time + duration;
    if (!track.output_end.is_finite() || end > track.output_end) {
      track.output_end = end;
    }
  }
  if (!track.current_frame.has_value() || clock_running_) {
    track.current_frame = frame;
  }
  const bool decode_late =
      VideoFrameSelector::IsLate(frame, clock_->Now(monotonic_micros_()),
                                 config_.sync.frame_drop_lateness_percent);
  track.staged_frames.push_back(
      StagedFrame{.frame = std::move(frame), .decode_late = decode_late});
}

void PlayerCore::HandleAudioBuffer(Track& track,
                                   const DecodedAudioBuffer& buffer) {
  ++snapshot_.frames.decoded;
  if (audio_converter_ == nullptr || track.audio == nullptr) {
    return;
  }
  AudioSpan span{.start = buffer.presentation_time,
                 .duration_us = 0,
                 .exact_duration_us = 0.0,
                 .sample_rate = buffer.sample_rate,
                 .microseconds_per_frame = 0.0};
  if (buffer.sample_rate > 0 && buffer.frame_count > 0) {
    span.exact_duration_us = static_cast<double>(buffer.frame_count) *
                             1'000'000.0 /
                             static_cast<double>(buffer.sample_rate);
    span.duration_us = static_cast<int64_t>(span.exact_duration_us);
    if (span.start.is_finite() && track.decoded_audio_end.is_finite()) {
      constexpr int64_t kTolerance = AudioContinuity::kToleranceMicroseconds;
      const int64_t gap =
          (span.start - track.decoded_audio_end).InMicroseconds();
      if ((gap < -kTolerance || gap > kTolerance) &&
          !FinishAudio(track, AudioDrainMode::kDiscontinuity)) {
        return;
      }
    }
    track.decoded_audio_end =
        span.start + TimeDelta::FromMicroseconds(span.duration_us);
  }
  auto converted = audio_converter_->ConvertAudioBlock(track.stream, buffer);
  if (converted.ok()) {
    StageConverted(track, *converted, span);
    return;
  }
  static_cast<void>(
      Deliver({.ticket = ticket_,
               .detail = PortError{.status = converted.status(),
                                   .category = PortErrorCategory::kOutput,
                                   .recovery = RecoveryHint::kFatal}}));
}

void PlayerCore::StageConverted(Track& track, const ConvertedAudioBlock& block,
                                const AudioSpan& fallback) const {
  const size_t channels = track.audio->Channels();
  const size_t output_frames = block.samples.size() / channels;
  if (output_frames == 0) {
    return;
  }
  AudioSpan span = fallback;
  if (block.content_duration > TimeDelta::Zero()) {
    span.start = block.content_start;
    span.duration_us = block.content_duration.InMicroseconds();
    span.microseconds_per_frame = static_cast<double>(span.duration_us) /
                                  static_cast<double>(output_frames);
  } else if (fallback.sample_rate > 0 && fallback.duration_us > 0) {
    span.microseconds_per_frame =
        fallback.exact_duration_us / static_cast<double>(output_frames);
  }
  StageAudio(track, block.samples, span, channels);
}

bool PlayerCore::FinishAudio(Track& track, AudioDrainMode mode) {
  if (audio_converter_ == nullptr || track.audio == nullptr) {
    return true;
  }
  auto drained = audio_converter_->DrainAudio(track.stream, mode);
  if (!drained.ok()) {
    static_cast<void>(
        Deliver({.ticket = ticket_,
                 .detail = PortError{.status = drained.status(),
                                     .category = PortErrorCategory::kOutput,
                                     .recovery = RecoveryHint::kFatal}}));
    return false;
  }
  const int32_t sample_rate = track.audio->SampleRate();
  const size_t frames = drained->samples.size() / track.audio->Channels();
  AudioSpan span{.start = track.continuity.ExpectedStart(),
                 .duration_us = 0,
                 .exact_duration_us = 0.0,
                 .sample_rate = sample_rate,
                 .microseconds_per_frame = 0.0};
  if (sample_rate > 0) {
    span.exact_duration_us = static_cast<double>(frames) * 1'000'000.0 /
                             static_cast<double>(sample_rate);
    span.duration_us = static_cast<int64_t>(span.exact_duration_us);
  }
  StageConverted(track, *drained, span);
  return true;
}

void PlayerCore::StageAudio(Track& track, std::span<const float> samples,
                            const AudioSpan& span, size_t channels) const {
  const size_t frames = samples.size() / channels;
  const int64_t duration_us = span.duration_us;
  const double microseconds_per_frame = span.microseconds_per_frame;
  const MediaTime expected = track.continuity.ExpectedStart();
  const AudioContinuityPlan plan = track.continuity.Plan(
      span.start, duration_us, frames, microseconds_per_frame,
      track.audio->CapacityFrames());
  const SeekTicket ticket = ticket_;
  const auto stage = [&track, channels, microseconds_per_frame, ticket](
                         std::vector<float> block, MediaTime start,
                         bool silence) {
    const size_t block_frames = block.size() / channels;
    if (start.is_finite()) {
      const MediaTime end =
          start +
          TimeDelta::FromMicroseconds(static_cast<int64_t>(std::llround(
              static_cast<double>(block_frames) * microseconds_per_frame)));
      if (!track.output_end.is_finite() || end > track.output_end) {
        track.output_end = end;
      }
    }
    track.staged_audio.push_back(
        {.samples = std::move(block),
         .channels = channels,
         .start = start,
         .microseconds_per_frame = microseconds_per_frame,
         .ticket = ticket,
         .silence = silence});
  };
  if (plan.silence_frames > 0) {
    stage(std::vector<float>(plan.silence_frames * channels, 0.0F), expected,
          true);
  }
  if (plan.skip_frames > 0 && config_.evidence != nullptr) {
    config_.evidence->Record(AudioSkippedEvidence(
        ticket_, track.stream.info.track_id, span.start,
        static_cast<int64_t>(plan.skip_frames), span.sample_rate));
  }
  if (plan.skip_frames >= frames) {
    return;
  }
  MediaTime start = span.start;
  if (plan.skip_frames > 0 && start.is_finite()) {
    start =
        start +
        TimeDelta::FromMicroseconds(static_cast<int64_t>(std::round(
            static_cast<double>(plan.skip_frames) * microseconds_per_frame)));
  }
  const auto kept = samples.subspan(plan.skip_frames * channels);
  stage(std::vector<float>(kept.begin(), kept.end()), start, false);
}

absl::Status PlayerCore::Initialise() {
  if (!control_->RunsTasksInCurrentSequence()) {
    return absl::FailedPreconditionError(
        "player creation requires control sequence");
  }
  if (config_.input_mode == InputMode::kFragments) {
    return absl::UnimplementedError(
        "the reference player does not transform fragments");
  }
  audio_converter_ =
      dynamic_cast<ReferenceAudioConverterProvider*>(&port_.get());
  if (audio_converter_ != nullptr) {
    auto status = audio_converter_->ConfigureAudioRateRange(
        config_.minimum_audible_rate, config_.maximum_audible_rate);
    if (!status.ok()) {
      return status;
    }
    status = audio_converter_->SetAudioPreservesPitch(config_.preserves_pitch);
    if (!status.ok()) {
      return status;
    }
    status = audio_converter_->SetAudioRate(config_.playback_rate);
    if (!status.ok()) {
      return status;
    }
  }
  for (auto& stream : config_.streams) {
    auto status = InitialiseTrack(stream);
    if (!status.ok()) {
      return status;
    }
  }
  auto status = InitialiseDecoders();
  if (!status.ok()) {
    return status;
  }
  status = InitialiseController();
  if (!status.ok()) {
    return status;
  }
  if (config_.evidence != nullptr) {
    config_.evidence->Record(PortAttachedEvidence(ticket_));
  }
  Update();
  return absl::OkStatus();
}

StreamFlowLimits PlayerCore::LimitsFor(StreamType type) const {
  const std::optional<StreamFlowLimits>& chosen = type == StreamType::kAudio
                                                      ? options_.audio_limits
                                                      : options_.video_limits;
  return chosen.has_value() ? *chosen
                            : PresentationController::DefaultLimits(type);
}

absl::Status PlayerCore::InitialiseController() {
  std::vector<StreamFlowConfig> streams;
  for (const Track& track : tracks_) {
    if (track.decoder == nullptr) {
      continue;
    }
    const StreamType type = track.stream.info.type();
    streams.push_back({.track_id = track.stream.info.track_id,
                       .type = type,
                       .limits = LimitsFor(type)});
  }
  if (streams.empty()) {
    return absl::OkStatus();
  }
  auto controller =
      PresentationController::Create(std::move(streams), config_.allow_preroll);
  if (!controller.ok()) {
    return controller.status();
  }
  controller_ = std::move(*controller);
  return absl::OkStatus();
}

absl::Status PlayerCore::InitialiseTrack(StreamConfig& stream) {
  CapabilityRequest request;
  request.stream = stream.info;
  request.mime_type = CapabilityMimeType(stream.info);
  request.encryption_scheme = stream.encryption_scheme;
  auto capability = port_.get().QueryDecoding(request);
  if (!capability.ok()) {
    return capability.status();
  }
  if (!capability->supported) {
    return absl::UnimplementedError("stream codec is unsupported");
  }
  Track track;
  track.stream = stream;
  if (stream.info.type() == StreamType::kVideo) {
    track.frames = std::make_shared<FrameQueue>(
        config_.sync.frame_drop_lateness_percent,
        FrameQueue::Recording{.recorder = config_.evidence,
                              .clock = clock_,
                              .monotonic_micros = monotonic_micros_,
                              .track_id = stream.info.track_id,
                              .consumed = ConsumptionNotifier()});
    if (holds_protected_samples_) {
      track.frames->MarkProtected();
    }
    auto sink = port_.get().CreateVideoSink(stream.output_mode);
    if (!sink.ok()) {
      return sink.status();
    }
    (*sink)->SetDisplaySettings(
        SinkDisplay(stream.encryption_scheme.has_value()));
    (*sink)->SetVideoInfo(std::get<VideoInfo>(stream.info.format));
    auto status = (*sink)->Start(track.frames);
    if (!status.ok()) {
      return status;
    }
    track.video_sink = std::move(*sink);
  } else if (stream.info.type() == StreamType::kAudio) {
    const auto& audio = std::get<AudioInfo>(stream.info.format);
    track.audio = std::make_shared<AudioRing>(
        static_cast<size_t>(std::max(audio.channel_count, 1)),
        static_cast<size_t>(std::max(audio.sample_rate, 1)) * kRingSeconds,
        audio.sample_rate, true, monotonic_micros_,
        AudioRecording{.recorder = config_.evidence,
                       .track_id = stream.info.track_id});
    auto sink = port_.get().CreateAudioSink();
    if (!sink.ok()) {
      return sink.status();
    }
    AudioInfo output = audio;
    output.sample_format = SampleFormat::kF32;
    auto status = (*sink)->Start(output, track.audio);
    if (!status.ok()) {
      return status;
    }
    track.audio_sink = std::move(*sink);
  }
  tracks_.push_back(std::move(track));
  if (stream.encryption_scheme.has_value()) {
    ApplyDisplaySettings();
  }
  return absl::OkStatus();
}

absl::Status PlayerCore::InitialiseDecoders() {
  const std::weak_ptr<PlayerCore> weak = weak_from_this();
  for (auto& track : tracks_) {
    if (track.stream.info.type() == StreamType::kText) {
      continue;
    }
    auto receiver =
        std::make_shared<DecoderReceiver>(weak, track.stream.info.track_id);
    DecoderChainConfig chain_config;
    chain_config.factory = &port_.get();
    chain_config.capabilities = &port_.get();
    chain_config.control = control_;
    chain_config.downstream = std::move(receiver);
    chain_config.stream = track.stream;
    chain_config.capability_request.stream = track.stream.info;
    chain_config.capability_request.mime_type =
        CapabilityMimeType(track.stream.info);
    chain_config.capability_request.encryption_scheme =
        track.stream.encryption_scheme;
    chain_config.settings = config_.decoder;
    if (track.stream.info.type() == StreamType::kVideo) {
      chain_config.observer = std::make_shared<DropObserver>(overload_height_);
    }
    auto chain = DecoderChain::Create(std::move(chain_config), ticket_);
    if (!chain.ok()) {
      return chain.status();
    }
    track.decoder = std::move(*chain);
  }
  return absl::OkStatus();
}

absl::Status PlayerCore::ValidateSample(const Track& track,
                                        const EncodedSample& sample) const {
  const uint32_t track_id = track.stream.info.track_id;
  if (sample.track_id != track_id || sample.data.empty() ||
      !ToMediaTime(sample.pts, Rounding::kNearest).has_value()) {
    return absl::InvalidArgumentError("invalid sample track or timestamp");
  }
  if (ValidateEncryption(sample) != EncryptionCheck::kValid ||
      (sample.encryption.has_value() &&
       track.stream.encryption_scheme != sample.encryption->scheme)) {
    return absl::InvalidArgumentError("invalid encryption metadata");
  }
  if (sample.config_change == nullptr) {
    return absl::OkStatus();
  }
  if (sample.config_change->track_id != track_id) {
    return absl::InvalidArgumentError(
        "configuration change cannot change track identity");
  }
  auto can_change = port_.get().CanChangeType(
      track.stream,
      StreamConfig{.info = *sample.config_change,
                   .encryption_scheme = track.stream.encryption_scheme,
                   .output_mode = track.stream.output_mode});
  if (!can_change.ok()) {
    return can_change.status();
  }
  if (!*can_change) {
    return absl::UnimplementedError("stream reconfiguration is unsupported");
  }
  return absl::OkStatus();
}

absl::Status PlayerCore::WriteSamples(SeekTicket ticket, uint32_t track_id,
                                      std::span<const EncodedSample> samples) {
  PortCallScope const scope;
  auto status = Check();
  if (!status.ok()) {
    return status;
  }
  if (ticket < ticket_) {
    return absl::OkStatus();
  }
  if (ticket > ticket_) {
    return absl::InvalidArgumentError("future ticket");
  }
  Track* track = Find(track_id);
  if (track == nullptr || samples.empty()) {
    return absl::InvalidArgumentError("invalid sample write");
  }
  if (config_.input_mode != InputMode::kSamples) {
    return absl::InvalidArgumentError("player uses fragments");
  }
  if (track->ended) {
    return absl::FailedPreconditionError("track has ended");
  }
  if (!track->granted) {
    return absl::FailedPreconditionError("write has no grant");
  }
  if (samples.size() > track->grant_max) {
    return absl::InvalidArgumentError("sample batch exceeds its grant");
  }
  for (const auto& sample : samples) {
    status = ValidateSample(*track, sample);
    if (!status.ok()) {
      return status;
    }
  }
  if (track->decoder == nullptr) {
    return absl::InvalidArgumentError("track has no decoder");
  }
  if (std::ranges::any_of(samples, &EncodedSample::protected_content)) {
    HoldProtectedSamples();
  }
  status = track->decoder->WriteSamples(ticket_, samples);
  if (!status.ok()) {
    return status;
  }
  track->granted = false;
  track->grant_max = 0;
  QueueVideoInfo(*track, samples);
  for (const auto& sample : samples) {
    if (sample.config_change != nullptr) {
      track->stream.info = *sample.config_change;
    }
  }
  Update();
  return absl::OkStatus();
}

void PlayerCore::QueueVideoInfo(Track& track,
                                std::span<const EncodedSample> samples) {
  if (track.video_sink == nullptr) {
    return;
  }
  if (track.video_info_unsettled && samples.front().config_change == nullptr) {
    track.video_sink->SetVideoInfo(
        std::get<VideoInfo>(track.stream.info.format));
  }
  track.video_info_unsettled = false;
  for (const auto& sample : samples) {
    if (sample.config_change == nullptr) {
      continue;
    }
    const auto* info = std::get_if<VideoInfo>(&sample.config_change->format);
    if (info == nullptr) {
      continue;
    }
    track.pending_video_info.push_back(
        {.from = ToMediaTime(sample.pts, Rounding::kNearest)
                     .value_or(MediaTime::Unknown()),
         .info = *info});
  }
}

void PlayerCore::ApplyDueVideoInfo(Track& track, MediaTime now) {
  if (track.video_sink == nullptr) {
    return;
  }
  while (!track.pending_video_info.empty()) {
    const PendingVideoInfo& next = track.pending_video_info.front();
    if (next.from.is_finite() && now.is_finite() && next.from > now) {
      return;
    }
    track.video_sink->SetVideoInfo(next.info);
    track.pending_video_info.pop_front();
  }
}

absl::Status PlayerCore::WriteFragment(SeekTicket ticket,
                                       uint32_t requested_track,
                                       const MediaFragment& fragment) {
  PortCallScope const scope;
  auto status = Check();
  if (!status.ok()) {
    return status;
  }
  if (ticket < ticket_) {
    return absl::OkStatus();
  }
  if (ticket != ticket_ || config_.input_mode != InputMode::kFragments ||
      fragment.track_ids.empty() || fragment.data.empty() ||
      std::ranges::find(fragment.track_ids, requested_track) ==
          fragment.track_ids.end() ||
      Find(requested_track) == nullptr) {
    return absl::InvalidArgumentError("invalid media fragment");
  }
  return absl::UnimplementedError(
      "the reference player does not transform fragments");
}

absl::Status PlayerCore::EndOfStream(SeekTicket ticket, uint32_t track_id) {
  PortCallScope const scope;
  auto status = Check();
  if (!status.ok()) {
    return status;
  }
  if (ticket < ticket_) {
    return absl::OkStatus();
  }
  if (ticket > ticket_) {
    return absl::InvalidArgumentError("future ticket");
  }
  Track* track = Find(track_id);
  if (track == nullptr) {
    return absl::InvalidArgumentError("unknown track");
  }
  if (!track->granted || track->ended) {
    return absl::FailedPreconditionError("end of stream has no grant");
  }
  if (track->decoder != nullptr) {
    status = track->decoder->EndOfStream(ticket_);
    if (!status.ok()) {
      return status;
    }
  }
  track->granted = false;
  track->grant_max = 0;
  track->ended = true;
  if (track->decoder == nullptr) {
    track->eos_notified = true;
    const StateChanged ended{.state = PlayerState::kEndOfStream,
                             .track_id = track_id};
    RecordState(ended, monotonic_micros_());
    return Deliver({.ticket = ticket_, .detail = ended});
  }
  Update();
  return absl::OkStatus();
}

void PlayerCore::ResetGeneration(SeekTicket ticket, MediaTime position,
                                 bool is_seek) {
  ticket_ = ticket;
  generation_position_ = position;
  audio_engaged_ = false;
  audio_stalled_ = false;
  audio_start_held_ = false;
  clock_running_ = false;
  grantable_.clear();
  snapshot_.frames = {};
  if (audio_converter_ != nullptr) {
    audio_converter_->ResetAudioConverters();
  }
  if (controller_.has_value()) {
    controller_->Reset();
  }
  for (auto& track : tracks_) {
    track.granted = false;
    track.grant_max = 0;
    track.ended = false;
    track.drained = false;
    track.eos_notified = false;
    track.needs_data_pending = false;
    track.staged_frames.clear();
    track.staged_audio.clear();
    if (!track.pending_video_info.empty()) {
      track.pending_video_info.clear();
      track.video_info_unsettled = true;
    }
    track.output_end = MediaTime::Unknown();
    track.discard_before =
        track.frames != nullptr ? position : MediaTime::Unknown();
    track.current_frame.reset();
    track.first_presentation = MediaTime::Unknown();
    track.lead_in_planned = false;
    track.lead_in_next = MediaTime::Unknown();
    track.lead_in_end = MediaTime::Unknown();
    if (track.frames != nullptr) {
      track.frames->Clear(is_seek ? position : MediaTime::Unknown());
    }
    if (track.audio != nullptr) {
      track.audio->Clear();
      track.audio->SetPaused(true);
      track.continuity.Reset(is_seek ? position : MediaTime::Unknown());
      track.decoded_audio_end = MediaTime::Unknown();
      audio_record_sequence_ = track.audio->LatestRead().sequence;
    }
    if (track.decoder != nullptr) {
      static_cast<void>(track.decoder->Flush(ticket));
    }
  }
  const int64_t now_us = monotonic_micros_();
  clock_->Reset(position, now_us);
  clock_->SetPaused(true, now_us);
  RecordClock(now_us);
  Update();
}

absl::Status PlayerCore::Seek(SeekTicket ticket, MediaTime position) {
  PortCallScope const scope;
  auto status = Check();
  if (!status.ok()) {
    return status;
  }
  if (ticket == 0 || ticket <= ticket_ || !position.is_finite()) {
    return absl::InvalidArgumentError("invalid seek");
  }
  ResetGeneration(ticket, position, true);
  return absl::OkStatus();
}

absl::Status PlayerCore::Flush(SeekTicket ticket) {
  PortCallScope const scope;
  auto status = Check();
  if (!status.ok()) {
    return status;
  }
  if (ticket == 0 || ticket <= ticket_) {
    return absl::InvalidArgumentError("invalid flush ticket");
  }
  const MediaTime position = clock_->Now(monotonic_micros_());
  ResetGeneration(ticket, position, false);
  return absl::OkStatus();
}

absl::Status PlayerCore::SetPlaybackRate(double rate) {
  PortCallScope const scope;
  auto status = Check();
  if (!status.ok()) {
    return status;
  }
  if (!std::isfinite(rate) || rate < 0) {
    return absl::InvalidArgumentError("invalid playback rate");
  }
  rate_ = rate;
  if (audio_converter_ != nullptr) {
    status = audio_converter_->SetAudioRate(rate);
    if (!status.ok()) {
      return status;
    }
  }
  const int64_t now_us = monotonic_micros_();
  clock_->SetRate(rate, now_us);
  RecordClock(now_us);
  RestartDropWindows();
  if (controller_.has_value()) {
    status = controller_->SetRate(rate);
    if (!status.ok()) {
      return status;
    }
  }
  for (const auto& track : tracks_) {
    if (track.audio_sink != nullptr) {
      static_cast<void>(track.audio_sink->GetOutputLatency());
    }
  }
  Update();
  return absl::OkStatus();
}

absl::Status PlayerCore::SetPreservesPitch(bool preserves_pitch) {
  PortCallScope const scope;
  auto status = Check();
  if (!status.ok()) {
    return status;
  }
  if (audio_converter_ != nullptr) {
    status = audio_converter_->SetAudioPreservesPitch(preserves_pitch);
    if (!status.ok()) {
      return status;
    }
  }
  return absl::OkStatus();
}

absl::Status PlayerCore::SetDisplaySettings(const DisplaySettings& display) {
  PortCallScope const scope;
  auto status = Check();
  if (!status.ok()) {
    return status;
  }
  config_.display = display;
  ApplyDisplaySettings();
  return absl::OkStatus();
}

bool PlayerCore::HoldsProtectedTrack() const {
  return holds_protected_samples_ ||
         std::ranges::any_of(tracks_, [](const Track& track) {
           return track.stream.encryption_scheme.has_value();
         });
}

void PlayerCore::HoldProtectedSamples() {
  if (holds_protected_samples_) {
    return;
  }
  holds_protected_samples_ = true;
  for (const Track& track : tracks_) {
    if (track.frames != nullptr) {
      track.frames->MarkProtected();
    }
  }
  ApplyDisplaySettings();
}

DisplaySettings PlayerCore::SinkDisplay(bool joining_protected) const {
  DisplaySettings display = config_.display;
  if (joining_protected || HoldsProtectedTrack()) {
    display.fill.mode = VideoFillMode::kSolid;
  }
  return display;
}

void PlayerCore::ApplyDisplaySettings() {
  const DisplaySettings display = SinkDisplay(false);
  for (auto& track : tracks_) {
    if (track.video_sink != nullptr) {
      track.video_sink->SetDisplaySettings(display);
    }
  }
}

absl::Status PlayerCore::SetVolume(double volume) {
  PortCallScope const scope;
  auto status = Check();
  if (!status.ok()) {
    return status;
  }
  if (!std::isfinite(volume) || volume < 0 || volume > 1) {
    return absl::InvalidArgumentError("volume must be in [0, 1]");
  }
  volume_ = volume;
  if (audio_converter_ != nullptr) {
    status = audio_converter_->SetAudioVolume(volume);
    if (!status.ok()) {
      return status;
    }
  }
  return absl::OkStatus();
}

absl::Status PlayerCore::SetBounds(uint32_t track_id, OutputBounds bounds) {
  PortCallScope const scope;
  auto status = Check();
  if (!status.ok()) {
    return status;
  }
  Track* track = Find(track_id);
  if (track == nullptr || track->stream.info.type() != StreamType::kVideo ||
      track->stream.output_mode != OutputMode::kPunchOut || bounds.width < 0 ||
      bounds.height < 0) {
    return absl::InvalidArgumentError("invalid video bounds");
  }
  return track->video_sink->SetBounds(bounds);
}

absl::StatusOr<PlaybackSnapshot> PlayerCore::GetSnapshot() const {
  PortCallScope const scope;
  auto status = Check();
  if (!status.ok()) {
    return status;
  }
  PlaybackSnapshot result = snapshot_;
  RefreshAudioClock();
  result.media_time = clock_->Now(monotonic_micros_());
  bool found_audio_sink = false;
  bool found_display = false;
  bool found_sampling = false;
  const bool protected_load = HoldsProtectedTrack();
  FrameSampling sampling = FrameSampling::kNone;
  result.output.overload_height =
      overload_height_->load(std::memory_order_relaxed);
  for (const auto& track : tracks_) {
    if (track.frames != nullptr) {
      result.frames.dropped += track.frames->DroppedFrames();
    }
    if (track.decoder != nullptr) {
      result.frames.corrupted += track.decoder->GetStats().corrupted;
    }
    if (track.video_sink != nullptr && !found_sampling) {
      found_sampling = true;
      sampling = track.video_sink->GetFrameSampling();
    }
    if (track.video_sink != nullptr && !found_display) {
      const DisplayBox box = track.video_sink->GetDisplayBox();
      if (box.width > 0 && box.height > 0) {
        found_display = true;
        result.output.display_width = box.width;
        result.output.display_height = box.height;
      }
    }
    if (track.audio_sink != nullptr && !found_audio_sink) {
      found_audio_sink = true;
      auto latency = track.audio_sink->GetOutputLatency();
      if (latency.ok()) {
        result.audio_output_latency = *latency;
      }
    }
  }
  result.frame_sampling = protected_load ? FrameSampling::kNone : sampling;
  return result;
}

absl::StatusOr<std::optional<DecodedVideoFrame>> PlayerCore::GetCurrentFrame(
    uint32_t track_id) const {
  PortCallScope const scope;
  auto status = Check();
  if (!status.ok()) {
    return status;
  }
  const Track* track = Find(track_id);
  if (track == nullptr || track->stream.info.type() != StreamType::kVideo ||
      track->stream.output_mode != OutputMode::kTexture) {
    return absl::InvalidArgumentError(
        "current frame requires a texture video track");
  }
  return track->current_frame;
}

absl::Status PlayerCore::InjectError(PortError error) {
  PortCallScope const scope;
  auto status = Check();
  if (!status.ok()) {
    return status;
  }
  if (error.status.ok()) {
    return absl::InvalidArgumentError("an injected error needs a failure");
  }
  return Deliver({.ticket = ticket_, .detail = std::move(error)});
}

absl::Status PlayerCore::Stop() {
  PortCallScope const scope;
  if (stopped_) {
    return absl::OkStatus();
  }
  if (!control_->RunsTasksInCurrentSequence()) {
    return absl::FailedPreconditionError("stop requires control sequence");
  }
  for (auto& track : tracks_) {
    track.staged_frames.clear();
    track.staged_audio.clear();
    if (track.decoder != nullptr) {
      auto status = track.decoder->Stop();
      if (!status.ok()) {
        return status;
      }
    }
    if (track.video_sink != nullptr) {
      auto status = track.video_sink->Stop();
      if (!status.ok()) {
        return status;
      }
    }
    if (track.audio_sink != nullptr) {
      auto status = track.audio_sink->Stop();
      if (!status.ok()) {
        return status;
      }
    }
  }
  stopped_ = true;
  callbacks_.reset();
  return absl::OkStatus();
}

}

absl::StatusOr<std::unique_ptr<Player>> CreateReferencePlayer(
    PlayerConfig config, std::shared_ptr<PlayerCallbacks> callbacks, Port& port,
    std::shared_ptr<ControlTaskRunner> control,
    std::function<int64_t()> monotonic_micros, ReferencePlayerOptions options) {
  if (config.api_version != kApiVersion || config.initial_ticket == 0 ||
      config.streams.empty() || callbacks == nullptr || control == nullptr) {
    return absl::InvalidArgumentError("invalid player configuration");
  }
  if (config.sync.frame_drop_lateness_percent < 0 ||
      config.sync.frame_drop_lateness_percent > kMaxLatenessPercent ||
      std::abs(config.sync.audio_offset_ms) > kMaxAudioOffsetMs) {
    return absl::InvalidArgumentError("invalid synchronisation settings");
  }
  for (size_t i = 0; i < config.streams.size(); ++i) {
    if (std::ranges::any_of(
            config.streams.begin(),
            config.streams.begin() + static_cast<std::ptrdiff_t>(i),
            [&config, i](const StreamConfig& earlier) {
              return earlier.info.track_id == config.streams[i].info.track_id;
            })) {
      return absl::InvalidArgumentError("duplicate track identifier");
    }
  }
  auto player = std::make_shared<PlayerCore>(
      std::move(config), std::move(callbacks), port, std::move(control),
      std::move(monotonic_micros), std::move(options));
  auto status = player->Initialise();
  if (!status.ok()) {
    static_cast<void>(player->Stop());
    return status;
  }
  class SharedPlayer final : public Player, public ReferencePlayerTestHooks {
   public:
    explicit SharedPlayer(std::shared_ptr<PlayerCore> core)
        : core_(std::move(core)) {}
    absl::Status WriteSamples(SeekTicket ticket, uint32_t track_id,
                              std::span<const EncodedSample> samples) override {
      return core_->WriteSamples(ticket, track_id, samples);
    }
    absl::Status WriteFragment(SeekTicket ticket, uint32_t requested_track,
                               const MediaFragment& fragment) override {
      return core_->WriteFragment(ticket, requested_track, fragment);
    }
    absl::Status EndOfStream(SeekTicket ticket, uint32_t track_id) override {
      return core_->EndOfStream(ticket, track_id);
    }
    absl::Status Seek(SeekTicket ticket, MediaTime position) override {
      return core_->Seek(ticket, position);
    }
    absl::Status Flush(SeekTicket ticket) override {
      return core_->Flush(ticket);
    }
    absl::Status SetPlaybackRate(double rate) override {
      return core_->SetPlaybackRate(rate);
    }
    absl::Status SetPreservesPitch(bool preserves_pitch) override {
      return core_->SetPreservesPitch(preserves_pitch);
    }
    absl::Status SetDisplaySettings(const DisplaySettings& display) override {
      return core_->SetDisplaySettings(display);
    }
    absl::Status SetVolume(double volume) override {
      return core_->SetVolume(volume);
    }
    absl::Status SetBounds(uint32_t track_id, OutputBounds bounds) override {
      return core_->SetBounds(track_id, bounds);
    }
    absl::StatusOr<PlaybackSnapshot> GetSnapshot() const override {
      return core_->GetSnapshot();
    }
    absl::StatusOr<std::optional<DecodedVideoFrame>> GetCurrentFrame(
        uint32_t track_id) const override {
      return core_->GetCurrentFrame(track_id);
    }
    absl::Status Stop() override { return core_->Stop(); }
    absl::Status InjectError(PortError error) override {
      return core_->InjectError(std::move(error));
    }

   private:
    std::shared_ptr<PlayerCore> core_;
  };
  return std::unique_ptr<Player>(new SharedPlayer(std::move(player)));
}

}
