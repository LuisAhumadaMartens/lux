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
#include <memory>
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
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/encryption_info.h"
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
#include "penumbra/reference_player/media_clock.h"
#include "penumbra/reference_player/video_frame_selector.h"

namespace penumbra {
namespace {

constexpr int64_t kAudioClockSlewMicros = 300'000;
constexpr int64_t kLatencyChangeThresholdMicros = 1'000;
constexpr int32_t kMaxLatenessPercent = 1000;
constexpr int32_t kMaxAudioOffsetMs = 10'000;
constexpr int64_t kPollIntervalMilliseconds = 10;
constexpr int kStalledConsumerPolls = 50;
constexpr int64_t kRingSeconds = 6;
constexpr size_t kVideoHighWater = 8;
constexpr size_t kMaxBacklogSamples = 8192;
constexpr size_t kMaxBacklogBytes = size_t{128} * 1024 * 1024;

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

class FrameQueue final : public VideoFrameSource {
 public:
  static constexpr size_t kCapacity = 16;

  explicit FrameQueue(int32_t lateness_percent)
      : slots_(kCapacity),
        selection_frames_(kCapacity),
        selector_(lateness_percent) {}

  void Push(DecodedVideoFrame frame) {
    const size_t head = head_.load(std::memory_order_relaxed);
    const size_t tail = tail_.load(std::memory_order_acquire);
    if (head - tail == kCapacity) {
      ++overflow_drops_;
      return;
    }
    slots_[head % kCapacity] = frame;
    latest_ = std::move(frame);
    head_.store(head + 1, std::memory_order_release);
  }

  std::optional<DecodedVideoFrame> TakeDueFrame(
      MediaTime time) noexcept override {
    take_calls_.fetch_add(1, std::memory_order_relaxed);
    const size_t tail = tail_.load(std::memory_order_relaxed);
    const size_t head = head_.load(std::memory_order_acquire);
    const size_t count = std::min(head - tail, kCapacity);
    if (count == 0) {
      return std::nullopt;
    }
    for (size_t index = 0; index < count; ++index) {
      selection_frames_[index] = slots_[(tail + index) % kCapacity];
    }
    const VideoFrameSelection selection =
        selector_.Select({selection_frames_.data(), count}, time);
    if (!selection.frame_index.has_value()) {
      if (selection.dropped_frames > 0) {
        size_t expected_tail = tail;
        static_cast<void>(tail_.compare_exchange_strong(
            expected_tail, tail + selection.dropped_frames,
            std::memory_order_release, std::memory_order_relaxed));
      }
      dropped_frames_.store(selector_.DroppedFrames(),
                            std::memory_order_relaxed);
      return std::nullopt;
    }
    const size_t selected = *selection.frame_index;
    DecodedVideoFrame frame = std::move(selection_frames_[selected]);
    size_t expected_tail = tail;
    if (!tail_.compare_exchange_strong(expected_tail, tail + selected + 1,
                                       std::memory_order_release,
                                       std::memory_order_relaxed)) {
      return std::nullopt;
    }
    dropped_frames_.store(selector_.DroppedFrames(), std::memory_order_relaxed);
    return frame;
  }

  [[nodiscard]] std::optional<DecodedVideoFrame> Current() const {
    return latest_;
  }

  [[nodiscard]] size_t Size() const {
    return head_.load(std::memory_order_relaxed) -
           tail_.load(std::memory_order_acquire);
  }

  [[nodiscard]] uint64_t TakeCalls() const {
    return take_calls_.load(std::memory_order_relaxed);
  }

  void Clear() {
    size_t tail = tail_.load(std::memory_order_relaxed);
    const size_t head = head_.load(std::memory_order_acquire);
    while (tail < head &&
           !tail_.compare_exchange_weak(tail, head, std::memory_order_release,
                                        std::memory_order_relaxed)) {
    }
    latest_.reset();
    selector_.Reset();
    dropped_frames_.store(0, std::memory_order_relaxed);
    overflow_drops_ = 0;
  }

  [[nodiscard]] uint64_t DroppedFrames() const {
    return dropped_frames_.load(std::memory_order_relaxed) + overflow_drops_;
  }

 private:
  std::vector<DecodedVideoFrame> slots_;
  std::vector<DecodedVideoFrame> selection_frames_;
  std::atomic<size_t> head_{0};
  std::atomic<size_t> tail_{0};
  std::optional<DecodedVideoFrame> latest_;
  VideoFrameSelector selector_;
  std::atomic<uint64_t> dropped_frames_{0};
  std::atomic<uint64_t> take_calls_{0};
  uint64_t overflow_drops_ = 0;
};

class PlayerCore final : public Player,
                         public std::enable_shared_from_this<PlayerCore> {
 public:
  PlayerCore(PlayerConfig config, std::shared_ptr<PlayerCallbacks> callbacks,
             Port& port, std::shared_ptr<ControlTaskRunner> control,
             std::function<int64_t()> monotonic_micros)
      : config_(std::move(config)),
        callbacks_(std::move(callbacks)),
        port_(port),
        control_(std::move(control)),
        ticket_(config_.initial_ticket),
        monotonic_micros_(monotonic_micros ? std::move(monotonic_micros)
                                           : MonotonicMicros) {}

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
  absl::Status SetVolume(double volume) override;
  absl::Status SetBounds(uint32_t track_id, OutputBounds bounds) override;
  absl::StatusOr<PlaybackSnapshot> GetSnapshot() const override;
  absl::StatusOr<std::optional<DecodedVideoFrame>> GetCurrentFrame(
      uint32_t track_id) const override;
  absl::Status Stop() override;
  absl::Status InjectError(PortError error);

 private:
  struct Track {
    StreamConfig stream;
    std::unique_ptr<DecoderChain> decoder;
    std::unique_ptr<VideoSink> video_sink;
    std::unique_ptr<AudioSink> audio_sink;
    std::shared_ptr<FrameQueue> frames;
    std::shared_ptr<AudioRing> audio;
    AudioContinuity continuity;
    std::optional<StateChanged> pending_end_of_stream;
    uint64_t observed_read_calls = 0;
    int idle_polls = 0;
    bool granted = false;
    size_t grant_max = 0;
    bool ended = false;
    bool eos_notified = false;
    bool needs_data_pending = false;
    std::deque<EncodedSample> backlog;
    size_t backlog_bytes = 0;
    size_t chain_grant = 0;
    size_t input_grant_max = 0;
    bool end_queued = false;
    std::optional<DecodedVideoFrame> current_frame;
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
  void HandleNeedsData(Track& track, const NeedsData& needs);
  void HandleVideoFrame(Track& track, DecodedVideoFrame frame);
  void HandleAudioBuffer(Track& track, const DecodedAudioBuffer& buffer);
  static void PushAudio(Track& track, std::span<const float> samples,
                        const DecodedAudioBuffer& buffer, size_t channels,
                        double microseconds_per_frame);
  void HandleStateChanged(Track& track, const StateChanged& state);
  void CompleteEndOfStream(Track& track, const StateChanged& state);
  void MaybeNotifyReady();
  [[nodiscard]] static bool HasPresentableOutput(const Track& track);
  void TryGrant(Track& track);
  void HandleBufferedNeedsData(Track& track, const NeedsData& needs);
  void RequestInput(Track& track);
  void FeedDecoder(Track& track);
  void FailTrack(absl::Status status);
  static void QueueSamples(Track& track,
                           std::span<const EncodedSample> samples);
  absl::Status ContinueBufferedInput(Track& track);
  static void ClearBacklog(Track& track);
  [[nodiscard]] static bool BuffersInput(const Track& track);
  [[nodiscard]] static bool OutputBackpressured(const Track& track);
  [[nodiscard]] static size_t OutputRoom(const Track& track);
  [[nodiscard]] static uint64_t ConsumerCalls(const Track& track);
  [[nodiscard]] static bool OutputPending(const Track& track);
  void SchedulePoll();
  void PollTrack(Track& track, bool& again);
  void PollOutput();
  [[nodiscard]] static bool ConsumerStalled(const Track& track);
  void RefreshAudioClock() const;
  void ReleaseAudioClock(int64_t now_us, bool resume) const;
  void FeedAudioClock(const Track& master, const AudioReadRecord& record,
                      int64_t now_us) const;
  void ApplyRateToTrack(Track& track, bool rate_state_changed);
  [[nodiscard]] const Track* AudioMaster() const;
  absl::Status InitialiseTrack(StreamConfig& stream);
  absl::Status InitialiseDecoders();
  absl::Status ValidateSample(const Track& track,
                              const EncodedSample& sample) const;
  void ResetGeneration(SeekTicket ticket, bool reset_clock, MediaTime position,
                       bool align_audio);

  PlayerConfig config_;
  std::shared_ptr<PlayerCallbacks> callbacks_;
  Port& port_;
  std::shared_ptr<ControlTaskRunner> control_;
  std::vector<Track> tracks_;
  SeekTicket ticket_;
  std::function<int64_t()> monotonic_micros_;
  double rate_ = 1.0;
  double volume_ = 1.0;
  bool stopped_ = false;
  bool playback_active_ = false;
  bool aggregate_eos_ = false;
  bool ready_notified_ = false;
  PlaybackSnapshot snapshot_;
  mutable MediaClock clock_;
  mutable uint64_t audio_record_sequence_ = 0;
  mutable bool audio_engaged_ = false;
  mutable bool audio_stalled_ = false;
  mutable TimeDelta audio_latency_ = TimeDelta::Unknown();
  bool poll_scheduled_ = false;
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
    return;
  }
  if (auto* frame = std::get_if<DecodedVideoFrame>(&event.detail)) {
    HandleVideoFrame(*track, std::move(*frame));
    return;
  }
  if (auto* audio = std::get_if<DecodedAudioBuffer>(&event.detail)) {
    HandleAudioBuffer(*track, *audio);
    return;
  }
  if (const auto* state = std::get_if<StateChanged>(&event.detail)) {
    HandleStateChanged(*track, *state);
    return;
  }
  if (const auto* error = std::get_if<PortError>(&event.detail)) {
    static_cast<void>(Deliver({.ticket = ticket_, .detail = *error}));
  }
}

void PlayerCore::HandleNeedsData(Track& track, const NeedsData& needs) {
  if (BuffersInput(track)) {
    HandleBufferedNeedsData(track, needs);
    return;
  }
  if (track.ended || track.granted || needs.max_samples == 0) {
    return;
  }
  track.needs_data_pending = true;
  track.grant_max = needs.max_samples;
  TryGrant(track);
}

void PlayerCore::TryGrant(Track& track) {
  if (track.ended || track.granted || !track.needs_data_pending) {
    return;
  }
  if (!playback_active_ && !config_.allow_preroll) {
    return;
  }
  track.needs_data_pending = false;
  track.granted = true;
  static_cast<void>(
      Deliver({.ticket = ticket_,
               .detail = NeedsData{.track_id = track.stream.info.track_id,
                                   .max_samples = track.grant_max}}));
}

void PlayerCore::HandleBufferedNeedsData(Track& track, const NeedsData& needs) {
  if (needs.max_samples == 0) {
    return;
  }
  track.chain_grant = needs.max_samples;
  track.input_grant_max = needs.max_samples;
  FeedDecoder(track);
  RequestInput(track);
}

void PlayerCore::RequestInput(Track& track) {
  if (track.ended || track.granted || track.needs_data_pending ||
      track.input_grant_max == 0 ||
      track.backlog.size() >= kMaxBacklogSamples ||
      track.backlog_bytes >= kMaxBacklogBytes) {
    return;
  }
  track.needs_data_pending = true;
  track.grant_max = track.input_grant_max;
  TryGrant(track);
}

void PlayerCore::FeedDecoder(Track& track) {
  if (stopped_ || track.chain_grant == 0 || track.decoder == nullptr) {
    return;
  }
  if (track.backlog.empty()) {
    if (track.end_queued) {
      track.end_queued = false;
      track.chain_grant = 0;
      const absl::Status status = track.decoder->EndOfStream(ticket_);
      if (!status.ok()) {
        FailTrack(status);
      }
    }
    return;
  }
  if (OutputBackpressured(track)) {
    if (playback_active_) {
      SchedulePoll();
    }
    return;
  }
  const size_t count =
      std::min({track.chain_grant, track.backlog.size(), OutputRoom(track)});
  std::vector<EncodedSample> batch(
      track.backlog.begin(),
      track.backlog.begin() + static_cast<std::ptrdiff_t>(count));
  track.chain_grant = 0;
  const absl::Status status = track.decoder->WriteSamples(ticket_, batch);
  if (!status.ok()) {
    FailTrack(status);
    return;
  }
  for (const EncodedSample& sample : batch) {
    track.backlog_bytes -= std::min(track.backlog_bytes, sample.data.size());
    if (sample.config_change != nullptr) {
      track.stream.info = *sample.config_change;
    }
  }
  track.backlog.erase(
      track.backlog.begin(),
      track.backlog.begin() + static_cast<std::ptrdiff_t>(count));
}

void PlayerCore::FailTrack(absl::Status status) {
  static_cast<void>(
      Deliver({.ticket = ticket_,
               .detail = PortError{.status = std::move(status),
                                   .category = PortErrorCategory::kDecode,
                                   .recovery = RecoveryHint::kFatal}}));
}

void PlayerCore::ClearBacklog(Track& track) {
  track.backlog.clear();
  track.backlog_bytes = 0;
  track.chain_grant = 0;
  track.input_grant_max = 0;
  track.end_queued = false;
  track.idle_polls = 0;
  track.observed_read_calls = ConsumerCalls(track);
}

bool PlayerCore::BuffersInput(const Track& track) {
  return track.frames != nullptr || track.audio != nullptr;
}

bool PlayerCore::OutputBackpressured(const Track& track) {
  if (ConsumerStalled(track)) {
    return false;
  }
  if (track.frames != nullptr) {
    return track.frames->Size() >= kVideoHighWater;
  }
  return track.audio != nullptr && track.audio->ReadCalls() > 0 &&
         track.audio->BufferedFrames() >
             static_cast<size_t>(
                 std::get<AudioInfo>(track.stream.info.format).sample_rate);
}

size_t PlayerCore::OutputRoom(const Track& track) {
  if (track.frames == nullptr || ConsumerStalled(track)) {
    return track.backlog.size();
  }
  return FrameQueue::kCapacity - track.frames->Size();
}

uint64_t PlayerCore::ConsumerCalls(const Track& track) {
  if (track.audio != nullptr) {
    return track.audio->ReadCalls();
  }
  return track.frames != nullptr ? track.frames->TakeCalls() : 0;
}

bool PlayerCore::OutputPending(const Track& track) {
  if (track.audio != nullptr) {
    return track.audio->BufferedFrames() > 0;
  }
  return track.frames != nullptr && track.frames->Size() > 0;
}

bool PlayerCore::ConsumerStalled(const Track& track) {
  return track.idle_polls >= kStalledConsumerPolls;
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

void PlayerCore::PollTrack(Track& track, bool& again) {
  const uint64_t calls = ConsumerCalls(track);
  if (calls != track.observed_read_calls) {
    track.observed_read_calls = calls;
    track.idle_polls = 0;
  } else if (track.idle_polls < kStalledConsumerPolls) {
    ++track.idle_polls;
  }
  if (track.pending_end_of_stream.has_value()) {
    if (!OutputPending(track) || ConsumerStalled(track)) {
      const StateChanged state = *track.pending_end_of_stream;
      track.pending_end_of_stream.reset();
      CompleteEndOfStream(track, state);
    } else if (playback_active_) {
      again = true;
    }
  }
  if (BuffersInput(track)) {
    FeedDecoder(track);
    RequestInput(track);
    if (track.chain_grant > 0 && !track.backlog.empty() && playback_active_) {
      again = true;
    }
  }
  if (track.needs_data_pending && !track.granted) {
    TryGrant(track);
    if (track.needs_data_pending && playback_active_) {
      again = true;
    }
  }
}

void PlayerCore::PollOutput() {
  poll_scheduled_ = false;
  if (stopped_) {
    return;
  }
  RefreshAudioClock();
  bool again = false;
  for (auto& track : tracks_) {
    if (track.audio != nullptr || track.frames != nullptr) {
      PollTrack(track, again);
    }
  }
  if (again) {
    SchedulePoll();
  }
}

const PlayerCore::Track* PlayerCore::AudioMaster() const {
  const auto it = std::ranges::find_if(
      tracks_, [](const Track& track) { return track.audio != nullptr; });
  return it == tracks_.end() ? nullptr : &*it;
}

void PlayerCore::RefreshAudioClock() const {
  const Track* master = AudioMaster();
  if (master == nullptr || master->audio == nullptr) {
    return;
  }
  const int64_t now_us = monotonic_micros_();
  const bool audible = playback_active_ &&
                       rate_ >= config_.minimum_audible_rate &&
                       rate_ <= config_.maximum_audible_rate;
  const AudioRing& ring = *master->audio;
  if (!audible || (master->ended && ring.BufferedFrames() == 0)) {
    ReleaseAudioClock(now_us, playback_active_);
    return;
  }
  const AudioReadRecord record = ring.LatestRead();
  if (record.sequence != audio_record_sequence_ &&
      record.media_time.is_finite()) {
    audio_record_sequence_ = record.sequence;
    FeedAudioClock(*master, record, now_us);
    return;
  }
  if (ring.Starved() && !audio_stalled_) {
    clock_.SetPaused(true, now_us);
    audio_stalled_ = true;
  }
}

void PlayerCore::ReleaseAudioClock(int64_t now_us, bool resume) const {
  if (resume && audio_stalled_) {
    clock_.SetPaused(false, now_us);
  }
  audio_stalled_ = false;
  if (audio_engaged_) {
    clock_.SetAudioActive(false, now_us);
    audio_engaged_ = false;
  }
}

void PlayerCore::FeedAudioClock(const Track& master,
                                const AudioReadRecord& record,
                                int64_t now_us) const {
  if (audio_stalled_) {
    clock_.SetPaused(false, now_us);
    audio_stalled_ = false;
  }
  TimeDelta latency = TimeDelta::Unknown();
  if (master.audio_sink != nullptr) {
    const auto reported = master.audio_sink->GetOutputLatency();
    if (reported.ok()) {
      latency = *reported;
    }
  }
  if (audio_engaged_ && latency.is_finite() && audio_latency_.is_finite() &&
      std::abs((latency - audio_latency_).InMicroseconds()) >
          kLatencyChangeThresholdMicros) {
    clock_.SlewAudioLatency(
        latency, TimeDelta::FromMilliseconds(config_.sync.audio_offset_ms),
        now_us, TimeDelta::FromMicroseconds(kAudioClockSlewMicros));
  }
  if (latency.is_finite()) {
    audio_latency_ = latency;
  }
  clock_.UpdateAudio({.media_time = record.media_time,
                      .output_latency = latency,
                      .audio_offset = TimeDelta::FromMilliseconds(
                          config_.sync.audio_offset_ms),
                      .observed_at_us = record.observed_at_us},
                     now_us);
  audio_engaged_ = true;
}

void PlayerCore::HandleVideoFrame(Track& track, DecodedVideoFrame frame) {
  ++snapshot_.frames.decoded;
  track.frames->Push(std::move(frame));
  auto current = track.frames->Current();
  if (current.has_value()) {
    track.current_frame = std::move(*current);
  }
  MaybeNotifyReady();
}

void PlayerCore::HandleAudioBuffer(Track& track,
                                   const DecodedAudioBuffer& buffer) {
  ++snapshot_.frames.decoded;
  if (audio_converter_ == nullptr || track.audio == nullptr) {
    return;
  }
  auto converted = audio_converter_->ConvertAudio(track.stream, buffer);
  if (converted.ok()) {
    const size_t channels = static_cast<size_t>(std::max(
        std::get<AudioInfo>(track.stream.info.format).channel_count, 1));
    const size_t output_frames = converted->size() / channels;
    double microseconds_per_frame = 0.0;
    if (output_frames > 0 && buffer.sample_rate > 0 && buffer.frame_count > 0) {
      microseconds_per_frame = static_cast<double>(buffer.frame_count) *
                               1'000'000.0 /
                               static_cast<double>(buffer.sample_rate) /
                               static_cast<double>(output_frames);
    }
    PushAudio(track, *converted, buffer, channels, microseconds_per_frame);
    MaybeNotifyReady();
    return;
  }
  static_cast<void>(
      Deliver({.ticket = ticket_,
               .detail = PortError{.status = converted.status(),
                                   .category = PortErrorCategory::kOutput,
                                   .recovery = RecoveryHint::kFatal}}));
}

void PlayerCore::PushAudio(Track& track, std::span<const float> samples,
                           const DecodedAudioBuffer& buffer, size_t channels,
                           double microseconds_per_frame) {
  const size_t frames = samples.size() / channels;
  int64_t duration_us = 0;
  if (buffer.sample_rate > 0 && buffer.frame_count > 0) {
    duration_us = static_cast<int64_t>(static_cast<double>(buffer.frame_count) *
                                       1'000'000.0 /
                                       static_cast<double>(buffer.sample_rate));
  }
  const MediaTime expected = track.continuity.ExpectedStart();
  const AudioContinuityPlan plan = track.continuity.Plan(
      buffer.presentation_time, duration_us, frames, microseconds_per_frame,
      track.audio->CapacityFrames());
  if (plan.silence_frames > 0) {
    const std::vector<float> silence(plan.silence_frames * channels, 0.0F);
    track.audio->Push(silence, expected, microseconds_per_frame);
  }
  if (plan.skip_frames >= frames) {
    return;
  }
  MediaTime start = buffer.presentation_time;
  if (plan.skip_frames > 0 && start.is_finite()) {
    start =
        start +
        TimeDelta::FromMicroseconds(static_cast<int64_t>(std::round(
            static_cast<double>(plan.skip_frames) * microseconds_per_frame)));
  }
  track.audio->Push(samples.subspan(plan.skip_frames * channels), start,
                    microseconds_per_frame);
}

void PlayerCore::HandleStateChanged(Track& track, const StateChanged& state) {
  if (state.state != PlayerState::kEndOfStream) {
    return;
  }
  if (playback_active_ && ConsumerCalls(track) > 0 && OutputPending(track) &&
      !ConsumerStalled(track)) {
    track.pending_end_of_stream = state;
    SchedulePoll();
    return;
  }
  CompleteEndOfStream(track, state);
}

bool PlayerCore::HasPresentableOutput(const Track& track) {
  if (track.eos_notified) {
    return true;
  }
  if (track.frames != nullptr) {
    return track.current_frame.has_value() || track.frames->Size() > 0;
  }
  return track.audio != nullptr && track.audio->BufferedFrames() > 0;
}

void PlayerCore::MaybeNotifyReady() {
  if (ready_notified_ || playback_active_ || stopped_) {
    return;
  }
  const bool ready = std::ranges::all_of(tracks_, [](const Track& track) {
    return track.decoder == nullptr || HasPresentableOutput(track);
  });
  if (!ready) {
    return;
  }
  ready_notified_ = true;
  static_cast<void>(
      Deliver({.ticket = ticket_,
               .detail = StateChanged{.state = PlayerState::kReady,
                                      .track_id = std::nullopt}}));
}

void PlayerCore::CompleteEndOfStream(Track& track, const StateChanged& state) {
  track.eos_notified = true;
  static_cast<void>(Deliver({.ticket = ticket_, .detail = state}));
  MaybeNotifyReady();
  const bool all_drained = std::ranges::all_of(
      tracks_, [](const Track& value) { return value.eos_notified; });
  if (!all_drained || aggregate_eos_) {
    return;
  }
  aggregate_eos_ = true;
  static_cast<void>(
      Deliver({.ticket = ticket_,
               .detail = StateChanged{.state = PlayerState::kEndOfStream,
                                      .track_id = std::nullopt}}));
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
  audio_converter_ = dynamic_cast<ReferenceAudioConverterProvider*>(&port_);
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
  return InitialiseDecoders();
}

absl::Status PlayerCore::InitialiseTrack(StreamConfig& stream) {
  CapabilityRequest request;
  request.stream = stream.info;
  request.mime_type = CapabilityMimeType(stream.info);
  request.encryption_scheme = stream.encryption_scheme;
  auto capability = port_.QueryDecoding(request);
  if (!capability.ok()) {
    return capability.status();
  }
  if (!capability->supported) {
    return absl::UnimplementedError("stream codec is unsupported");
  }
  Track track;
  track.stream = stream;
  if (stream.info.type() == StreamType::kVideo) {
    track.frames =
        std::make_shared<FrameQueue>(config_.sync.frame_drop_lateness_percent);
    auto sink = port_.CreateVideoSink(stream.output_mode);
    if (!sink.ok()) {
      return sink.status();
    }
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
        audio.sample_rate, false, monotonic_micros_);
    auto sink = port_.CreateAudioSink();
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
    chain_config.factory = &port_;
    chain_config.capabilities = &port_;
    chain_config.control = control_;
    chain_config.downstream = std::move(receiver);
    chain_config.stream = track.stream;
    chain_config.capability_request.stream = track.stream.info;
    chain_config.capability_request.mime_type =
        CapabilityMimeType(track.stream.info);
    chain_config.capability_request.encryption_scheme =
        track.stream.encryption_scheme;
    chain_config.settings = config_.decoder;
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
  auto can_change = port_.CanChangeType(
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
  const bool buffered = BuffersInput(*track);
  if (buffered) {
    QueueSamples(*track, samples);
  } else {
    status = track->decoder->WriteSamples(ticket_, samples);
    if (!status.ok()) {
      return status;
    }
  }
  track->granted = false;
  track->grant_max = 0;
  if (!buffered && samples.front().config_change != nullptr) {
    track->stream.info = *samples.front().config_change;
  }
  return buffered ? ContinueBufferedInput(*track) : absl::OkStatus();
}

void PlayerCore::QueueSamples(Track& track,
                              std::span<const EncodedSample> samples) {
  track.backlog.insert(track.backlog.end(), samples.begin(), samples.end());
  for (const auto& sample : samples) {
    track.backlog_bytes += sample.data.size();
  }
}

absl::Status PlayerCore::ContinueBufferedInput(Track& track) {
  FeedDecoder(track);
  return control_->PostTask(
      [weak = weak_from_this(), track_id = track.stream.info.track_id] {
        if (auto player = weak.lock()) {
          if (Track* current = player->Find(track_id);
              current != nullptr && !player->stopped_) {
            player->RequestInput(*current);
          }
        }
      },
      absl::ZeroDuration());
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
  if (BuffersInput(*track)) {
    track->end_queued = true;
  } else if (track->decoder != nullptr) {
    status = track->decoder->EndOfStream(ticket_);
    if (!status.ok()) {
      return status;
    }
  }
  track->granted = false;
  track->grant_max = 0;
  track->ended = true;
  if (BuffersInput(*track)) {
    FeedDecoder(*track);
    return absl::OkStatus();
  }
  if (track->decoder == nullptr) {
    track->eos_notified = true;
    status = Deliver({.ticket = ticket_,
                      .detail = StateChanged{.state = PlayerState::kEndOfStream,
                                             .track_id = track_id}});
    if (!status.ok()) {
      return status;
    }
    const bool all_drained = std::ranges::all_of(
        tracks_, [](const Track& value) { return value.eos_notified; });
    if (all_drained && !aggregate_eos_) {
      aggregate_eos_ = true;
      return Deliver({.ticket = ticket_,
                      .detail = StateChanged{.state = PlayerState::kEndOfStream,
                                             .track_id = std::nullopt}});
    }
  }
  return absl::OkStatus();
}

void PlayerCore::ResetGeneration(SeekTicket ticket, bool reset_clock,
                                 MediaTime position, bool align_audio) {
  ticket_ = ticket;
  aggregate_eos_ = false;
  ready_notified_ = false;
  audio_engaged_ = false;
  audio_stalled_ = false;
  snapshot_.frames = {};
  if (audio_converter_ != nullptr) {
    audio_converter_->ResetAudioConverters();
  }
  for (auto& track : tracks_) {
    track.granted = false;
    track.grant_max = 0;
    track.ended = false;
    track.eos_notified = false;
    track.needs_data_pending = false;
    ClearBacklog(track);
    track.current_frame.reset();
    if (track.frames != nullptr) {
      track.frames->Clear();
    }
    track.pending_end_of_stream.reset();
    if (track.audio != nullptr) {
      track.audio->Clear();
      track.continuity.Reset(align_audio ? position : MediaTime::Unknown());
      audio_record_sequence_ = track.audio->LatestRead().sequence;
    }
    if (track.decoder != nullptr) {
      static_cast<void>(track.decoder->Flush(ticket));
    }
  }
  if (reset_clock) {
    const int64_t now_us = monotonic_micros_();
    clock_.Reset(position, now_us);
    if (playback_active_) {
      clock_.SetPaused(false, now_us);
    }
  }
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
  ResetGeneration(ticket, true, position, true);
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
  const MediaTime position = clock_.Now(monotonic_micros_());
  ResetGeneration(ticket, true, position, false);
  return absl::OkStatus();
}

void PlayerCore::ApplyRateToTrack(Track& track, bool rate_state_changed) {
  if (track.audio_sink != nullptr &&
      track.stream.info.type() == StreamType::kAudio) {
    static_cast<void>(track.audio_sink->GetOutputLatency());
  }
  if (track.audio != nullptr) {
    if (rate_state_changed) {
      track.audio->SetPaused(!playback_active_);
    }
  }
  if (playback_active_ && track.pending_end_of_stream.has_value()) {
    SchedulePoll();
  }
  if (playback_active_) {
    TryGrant(track);
    if (BuffersInput(track)) {
      FeedDecoder(track);
      RequestInput(track);
    }
  }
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
  const bool was_active = playback_active_;
  rate_ = rate;
  if (audio_converter_ != nullptr) {
    status = audio_converter_->SetAudioRate(rate);
    if (!status.ok()) {
      return status;
    }
  }
  const int64_t now_us = monotonic_micros_();
  clock_.SetRate(rate, now_us);
  playback_active_ = rate > 0;
  if (!playback_active_) {
    audio_stalled_ = false;
  }
  clock_.SetPaused(!playback_active_ || audio_stalled_, now_us);
  if (was_active != playback_active_) {
    ready_notified_ = !playback_active_;
    static_cast<void>(
        Deliver({.ticket = ticket_,
                 .detail = StateChanged{.state = playback_active_
                                                     ? PlayerState::kPresenting
                                                     : PlayerState::kReady,
                                        .track_id = std::nullopt}}));
  }
  for (auto& track : tracks_) {
    ApplyRateToTrack(track, was_active != playback_active_);
  }
  RefreshAudioClock();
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
  result.media_time = clock_.Now(monotonic_micros_());
  bool found_audio_sink = false;
  for (const auto& track : tracks_) {
    if (track.frames != nullptr) {
      result.frames.dropped += track.frames->DroppedFrames();
    }
    if (track.decoder != nullptr) {
      const DecoderChainStats stats = track.decoder->GetStats();
      result.frames.dropped += stats.Dropped();
      result.frames.corrupted += stats.corrupted;
    }
    if (track.audio_sink != nullptr && !found_audio_sink) {
      found_audio_sink = true;
      auto latency = track.audio_sink->GetOutputLatency();
      if (latency.ok()) {
        result.audio_output_latency = *latency;
      }
    }
  }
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
    ClearBacklog(track);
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
    std::function<int64_t()> monotonic_micros) {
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
      std::move(monotonic_micros));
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
