#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <ostream>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "gtest/gtest.h"
#include "penumbra/interface/callback_dispatcher.h"
#include "penumbra/interface/components.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/shared_bytes.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/interface/task_runner.h"
#include "penumbra_conformance/conformance.h"
#include "penumbra_conformance/control_runner_adapter.h"
#include "penumbra_conformance/port_harness.h"
#include "umbra/base/task_runner.h"

namespace penumbra::conformance {

std::string CapabilityName(Capability capability) {
  switch (capability) {
    case Capability::kDataRequestHook:
      return "data-request-hook";
    case Capability::kAsyncGrants:
      return "async-grants";
    case Capability::kErrorInjection:
      return "error-injection";
    case Capability::kClockAdvance:
      return "clock-advance";
    case Capability::kFragmentInput:
      return "fragment-input";
    case Capability::kPunchOutOutput:
      return "punch-out-output";
    case Capability::kTextureOutput:
      return "texture-output";
    case Capability::kComponents:
      return "components";
    case Capability::kDecoderVideoFixture:
      return "decoder-video-fixture";
    case Capability::kDecoderAudioFixture:
      return "decoder-audio-fixture";
    case Capability::kVsyncDrive:
      return "vsync-drive";
    case Capability::kAudioRenderDrive:
      return "audio-render-drive";
    case Capability::kHttpFixture:
      return "http-fixture";
    case Capability::kTransportStep:
      return "transport-step";
    case Capability::kCoarseHttpTiming:
      return "coarse-http-timing";
    case Capability::kFallbackDemuxer:
      return "fallback-demuxer";
    case Capability::kByteStreamFixture:
      return "byte-stream-fixture";
    case Capability::kByteStreamStep:
      return "byte-stream-step";
    case Capability::kByteStreamErrorFixture:
      return "byte-stream-error-fixture";
    case Capability::kByteStreamRangeFixture:
      return "byte-stream-range-fixture";
    case Capability::kByteStreamHttpRangeFixture:
      return "byte-stream-http-range-fixture";
    case Capability::kElementaryStreamFixture:
      return "elementary-stream-fixture";
    case Capability::kElementaryStreamStep:
      return "elementary-stream-step";
    case Capability::kElementaryStreamErrorFixture:
      return "elementary-stream-error-fixture";
    case Capability::kPresentationFixture:
      return "presentation-fixture";
    case Capability::kEvidence:
      return "evidence";
    case Capability::kVideoOutputDrive:
      return "video-output-drive";
  }
  return "unknown";
}

void PrintTo(const PortCase& port_case, std::ostream* out) {
  *out << port_case.name;
}

std::string PortCaseName(const ::testing::TestParamInfo<PortCase>& info) {
  return info.param.name;
}

absl::Status PortHarness::RequestData([[maybe_unused]] Player& player,
                                      [[maybe_unused]] uint32_t track_id,
                                      [[maybe_unused]] size_t max_samples) {
  return absl::UnimplementedError("port has no data request hook");
}

absl::Status PortHarness::RequestDecoderData([[maybe_unused]] Decoder& decoder,
                                             [[maybe_unused]] size_t count) {
  return absl::UnimplementedError("port has no decoder data request hook");
}

absl::StatusOr<DecoderVideoFixture> PortHarness::LoadDecoderVideoFixture() {
  return absl::UnimplementedError("port has no decoder video fixture");
}

absl::StatusOr<DecoderAudioFixture> PortHarness::LoadDecoderAudioFixture() {
  return absl::UnimplementedError("port has no decoder audio fixture");
}

absl::Status PortHarness::InjectError([[maybe_unused]] Player& player,
                                      [[maybe_unused]] const PortError& error) {
  return absl::UnimplementedError("port has no error injection hook");
}

absl::Status PortHarness::AdvancePlayback(
    [[maybe_unused]] Player& player, [[maybe_unused]] absl::Duration elapsed) {
  return absl::UnimplementedError("port has no clock advance hook");
}

std::optional<DecodedVideoFrame> PortHarness::DriveVsync(
    [[maybe_unused]] VideoSink& sink, [[maybe_unused]] MediaTime time) {
  return std::nullopt;
}

std::optional<MediaTime> PortHarness::DriveVideoOutput(
    [[maybe_unused]] Player& player, [[maybe_unused]] MediaTime time,
    [[maybe_unused]] FrameFate fate) {
  return std::nullopt;
}

size_t PortHarness::DriveAudioRender(
    [[maybe_unused]] AudioSink& sink,
    [[maybe_unused]] std::span<uint8_t> destination) {
  return 0;
}

absl::StatusOr<std::string> PortHarness::ServeHttp(
    [[maybe_unused]] const HttpFixture& fixture) {
  return absl::UnimplementedError("port has no HTTP fixture hook");
}

size_t PortHarness::StepTransport([[maybe_unused]] size_t max_events) {
  return 0;
}

absl::StatusOr<FallbackClip> PortHarness::LoadFallbackClip() {
  return absl::UnimplementedError("port has no fallback demuxer clip");
}

absl::StatusOr<ByteStreamFixture> PortHarness::LoadByteStreamFixture() {
  return absl::UnimplementedError("port has no byte stream fixture");
}

absl::StatusOr<ByteStreamFixture> PortHarness::LoadByteStreamRangeFixture() {
  return absl::UnimplementedError("port has no byte stream range fixture");
}

absl::StatusOr<ByteStreamFixture>
PortHarness::LoadByteStreamHttpRangeFixture() {
  return absl::UnimplementedError("port has no HTTP byte stream range fixture");
}

absl::StatusOr<std::string> PortHarness::LoadByteStreamErrorFixture() {
  return absl::UnimplementedError("port has no byte stream error fixture");
}

size_t PortHarness::StepByteStream([[maybe_unused]] size_t max_events) {
  return 0;
}

absl::StatusOr<ElementaryStreamFixture>
PortHarness::LoadElementaryStreamFixture() {
  return absl::UnimplementedError("port has no elementary stream fixture");
}

absl::StatusOr<std::string> PortHarness::LoadElementaryStreamErrorFixture() {
  return absl::UnimplementedError(
      "port has no elementary stream error fixture");
}

size_t PortHarness::StepElementaryStream([[maybe_unused]] size_t max_events) {
  return 0;
}

absl::StatusOr<PresentationFixture> PortHarness::LoadPresentationFixture() {
  return absl::UnimplementedError("port has no presentation fixture");
}

StreamConfig VideoStream(uint32_t track) {
  StreamConfig config;
  config.info.track_id = track;
  config.info.codec = CodecId::kH264;
  config.info.codec_string = "avc1.64001e";
  config.info.time_base = Rational::Of(1, 90000);
  VideoInfo video;
  video.coded_width = video.display_width = 640;
  video.coded_height = video.display_height = 360;
  config.info.format = video;
  return config;
}

StreamConfig AudioStream(uint32_t track) {
  StreamConfig config = VideoStream(track);
  config.info.codec = CodecId::kAac;
  config.info.codec_string = "mp4a.40.2";
  config.info.time_base = Rational::Of(1, 48000);
  config.info.format = AudioInfo{.sample_rate = 48000,
                                 .channel_count = 2,
                                 .channel_mask = 3,
                                 .sample_format = SampleFormat::kF32};
  return config;
}

PlayerConfig DefaultPlayerConfig() {
  PlayerConfig config;
  config.streams = {VideoStream(), AudioStream()};
  return config;
}

EncodedSample MakeSample(uint32_t track, int64_t index) {
  const bool video = track == kVideoTrack;
  EncodedSample sample;
  sample.track_id = track;
  sample.data = SharedBytes::Adopt({1, 2, 3, 4});
  sample.pts = {
      .value = index * (video ? 3000 : 1024),
      .time_base = video ? Rational::Of(1, 90000) : Rational::Of(1, 48000)};
  sample.key_frame = index == 0;
  return sample;
}

RecordingReceiver::RecordingReceiver(std::shared_ptr<ControlTaskRunner> control)
    : control_(std::move(control)) {}

absl::Status RecordingReceiver::OnEvent(PlayerEvent event) {
  const bool in_scope = CallbackScope::IsActive();
  const bool on_control = control_->RunsTasksInCurrentSequence();
  std::function<void(const PlayerEvent&)> observer;
  {
    std::scoped_lock const lock(mutex_);
    outside_scope_ += in_scope ? 0 : 1;
    off_control_ += on_control ? 0 : 1;
    observer = observer_;
  }
  if (observer) {
    observer(event);
  }
  std::scoped_lock const lock(mutex_);
  events_.push_back(std::move(event));
  consumed_.push_back(false);
  return absl::OkStatus();
}

void RecordingReceiver::SetObserver(
    std::function<void(const PlayerEvent&)> observer) {
  std::scoped_lock const lock(mutex_);
  observer_ = std::move(observer);
}

std::vector<PlayerEvent> RecordingReceiver::Events() const {
  std::scoped_lock const lock(mutex_);
  return events_;
}

size_t RecordingReceiver::OutsideCallbackScope() const {
  std::scoped_lock const lock(mutex_);
  return outside_scope_;
}

size_t RecordingReceiver::OffControlSequence() const {
  std::scoped_lock const lock(mutex_);
  return off_control_;
}

bool RecordingReceiver::ConsumeGrant(uint32_t track_id, SeekTicket ticket,
                                     size_t* max_samples) {
  std::scoped_lock const lock(mutex_);
  for (size_t i = 0; i < events_.size(); ++i) {
    const auto* needs = std::get_if<NeedsData>(&events_[i].detail);
    if (!consumed_[i] && needs != nullptr && needs->track_id == track_id &&
        events_[i].ticket == ticket) {
      consumed_[i] = true;
      *max_samples = needs->max_samples;
      return true;
    }
  }
  return false;
}

absl::Status RecordingDecoderReceiver::OnDecoded(DecoderEvent event) {
  const bool in_scope = CallbackScope::IsActive();
  std::scoped_lock const lock(mutex_);
  outside_scope_ += in_scope ? 0 : 1;
  events_.push_back(std::move(event));
  consumed_.push_back(false);
  return absl::OkStatus();
}

std::vector<DecoderEvent> RecordingDecoderReceiver::Events() const {
  std::scoped_lock const lock(mutex_);
  return events_;
}

size_t RecordingDecoderReceiver::OutsideCallbackScope() const {
  std::scoped_lock const lock(mutex_);
  return outside_scope_;
}

bool RecordingDecoderReceiver::ConsumeGrant(SeekTicket ticket,
                                            size_t* max_samples) {
  std::scoped_lock const lock(mutex_);
  for (size_t i = 0; i < events_.size(); ++i) {
    const auto* needs = std::get_if<NeedsData>(&events_[i].detail);
    if (!consumed_[i] && needs != nullptr && events_[i].ticket == ticket) {
      consumed_[i] = true;
      *max_samples = needs->max_samples;
      return true;
    }
  }
  return false;
}

void PortConformanceTest::SetUp() {
  control_ = std::make_shared<ControlRunnerAdapter>(
      environment_.CreateSequencedTaskRunner(
          umbra::base::TaskPriority::kControl));
  receiver_ = std::make_shared<RecordingReceiver>(control_);
  last_pump_ = std::chrono::steady_clock::now();
  harness_ = GetParam().factory(control_);
  ASSERT_NE(harness_, nullptr);
}

void PortConformanceTest::TearDown() {
  pump_hook_ = nullptr;
  Run([this] {
    for (auto& extra : extra_players_) {
      EXPECT_TRUE(extra->Stop().ok());
    }
    for (auto& extra : extra_dispatchers_) {
      extra->Stop();
    }
    extra_players_.clear();
    if (player_ != nullptr) {
      EXPECT_TRUE(player_->Stop().ok());
    }
    if (dispatcher_ != nullptr) {
      dispatcher_->Stop();
    }
    player_.reset();
  });
}

bool PortConformanceTest::Has(Capability capability) {
  return GetParam().capabilities.contains(capability);
}

void PortConformanceTest::Run(ControlTaskRunner::Task task) {
  ASSERT_TRUE(control_->PostTask(std::move(task), absl::ZeroDuration()).ok());
  environment_.RunUntilIdle();
}

void PortConformanceTest::Settle() { environment_.RunUntilIdle(); }

void PortConformanceTest::Pump() {
  const auto now = std::chrono::steady_clock::now();
  if (Has(Capability::kAsyncGrants)) {
    environment_.FastForwardBy(absl::FromChrono(now - last_pump_));
  }
  last_pump_ = now;
  environment_.RunUntilIdle();
  if (pump_hook_) {
    pump_hook_();
  }
}

void PortConformanceTest::SetPumpHook(std::function<void()> hook) {
  pump_hook_ = std::move(hook);
}

absl::Status PortConformanceTest::Create(
    PlayerConfig config, const std::function<void()>& on_created) {
  if (config.streams.empty()) {
    config.streams = {VideoStream(), AudioStream()};
  }
  config.allow_preroll = config.allow_preroll || Has(Capability::kAsyncGrants);
  ticket_ = config.initial_ticket;
  dispatcher_ = std::make_shared<CallbackDispatcher>(config.initial_ticket,
                                                     control_, receiver_);
  absl::Status status;
  Run([&] {
    auto result =
        harness_->UnderTest().CreatePlayer(std::move(config), dispatcher_);
    if (result.ok()) {
      player_ = std::move(*result);
      if (on_created) {
        on_created();
      }
    } else {
      status = result.status();
    }
  });
  return status;
}

absl::Status PortConformanceTest::CreateExtra(PlayerConfig config) {
  if (config.streams.empty()) {
    config.streams = {VideoStream(), AudioStream()};
  }
  auto dispatcher = std::make_shared<CallbackDispatcher>(
      config.initial_ticket, control_,
      std::make_shared<RecordingReceiver>(control_));
  absl::Status status;
  Run([&] {
    auto result =
        harness_->UnderTest().CreatePlayer(std::move(config), dispatcher);
    if (result.ok()) {
      extra_players_.push_back(std::move(*result));
      extra_dispatchers_.push_back(dispatcher);
    } else {
      status = result.status();
    }
  });
  return status;
}

absl::Status PortConformanceTest::TryCreate(
    PlayerConfig config, std::shared_ptr<PlayerCallbacks> callbacks) {
  absl::Status status;
  Run([&] {
    auto result = harness_->UnderTest().CreatePlayer(std::move(config),
                                                     std::move(callbacks));
    if (result.ok()) {
      EXPECT_TRUE((*result)->Stop().ok());
    } else {
      status = result.status();
    }
  });
  return status;
}

bool PortConformanceTest::Grant(uint32_t track_id, size_t max_samples) {
  return TakeGrant(track_id, max_samples).has_value();
}

std::optional<size_t> PortConformanceTest::TakeGrant(uint32_t track_id,
                                                     size_t max_samples) {
  if (Has(Capability::kDataRequestHook)) {
    absl::Status status;
    Run([&] {
      status = harness_->RequestData(*player_, track_id, max_samples);
    });
    if (!status.ok()) {
      ADD_FAILURE() << "data request hook failed: " << status;
      return std::nullopt;
    }
  }
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(30);
  while (true) {
    Pump();
    size_t granted = 0;
    if (receiver_->ConsumeGrant(track_id, ticket_, &granted)) {
      if (granted == 0) {
        return std::nullopt;
      }
      return granted;
    }
    if (Has(Capability::kDataRequestHook) || !Has(Capability::kAsyncGrants) ||
        std::chrono::steady_clock::now() >= deadline) {
      return std::nullopt;
    }
    std::this_thread::yield();
  }
}

bool PortConformanceTest::WaitForEvents(
    const std::function<bool(const std::vector<PlayerEvent>&)>& done) {
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(30);
  while (true) {
    Pump();
    if (done(receiver_->Events())) {
      return true;
    }
    if (!Has(Capability::kAsyncGrants) ||
        std::chrono::steady_clock::now() >= deadline) {
      return false;
    }
    std::this_thread::yield();
  }
}

bool PortConformanceTest::HasGrantSource() {
  return Has(Capability::kDataRequestHook) || Has(Capability::kAsyncGrants);
}

bool PortConformanceTest::Feed(uint32_t track_id,
                               const std::vector<EncodedSample>& samples,
                               size_t* next, size_t limit) {
  limit = std::min(limit, samples.size());
  while (*next < limit) {
    const std::optional<size_t> granted = TakeGrant(track_id, limit - *next);
    if (!granted.has_value()) {
      ADD_FAILURE() << "no grant for track " << track_id << " at sample "
                    << *next;
      return false;
    }
    const size_t count = std::min(*granted, limit - *next);
    absl::Status status;
    Run([&] {
      status = player_->WriteSamples(
          ticket_, track_id,
          std::span<const EncodedSample>(samples).subspan(*next, count));
    });
    if (!status.ok()) {
      ADD_FAILURE() << "write failed: " << status;
      return false;
    }
    *next += count;
  }
  return true;
}

absl::Status PortConformanceTest::SetRate(double rate) {
  absl::Status status;
  Run([&] { status = player_->SetPlaybackRate(rate); });
  return status;
}

bool PortConformanceTest::EndInput(uint32_t track_id) {
  if (!TakeGrant(track_id, 1).has_value()) {
    ADD_FAILURE() << "no grant for the end of track " << track_id;
    return false;
  }
  absl::Status status;
  Run([&] { status = player_->EndOfStream(ticket_, track_id); });
  if (!status.ok()) {
    ADD_FAILURE() << "end of stream failed: " << status;
  }
  return status.ok();
}

std::optional<PlaybackSnapshot> PortConformanceTest::Snapshot() {
  absl::StatusOr<PlaybackSnapshot> snapshot;
  Run([&] { snapshot = player_->GetSnapshot(); });
  if (!snapshot.ok()) {
    ADD_FAILURE() << "snapshot failed: " << snapshot.status();
    return std::nullopt;
  }
  return *snapshot;
}

void PortConformanceTest::Pass(const PresentationFixture& fixture,
                               absl::Duration duration) {
  constexpr absl::Duration kStep = absl::Milliseconds(10);
  if (!fixture.steppable_clock) {
    const auto deadline =
        std::chrono::steady_clock::now() + absl::ToChronoMilliseconds(duration);
    do {
      Pump();
      std::this_thread::yield();
    } while (std::chrono::steady_clock::now() < deadline);
    return;
  }
  for (absl::Duration elapsed; elapsed < duration; elapsed += kStep) {
    absl::Status status;
    Run([&] { status = harness_->AdvancePlayback(*player_, kStep); });
    if (!status.ok()) {
      ADD_FAILURE() << "advance failed: " << status;
      return;
    }
  }
  Settle();
}

bool PortConformanceTest::Elapse(
    const PresentationFixture& fixture, absl::Duration limit,
    const std::function<bool(const std::vector<PlayerEvent>&)>& done) {
  if (!fixture.steppable_clock) {
    return WaitForEvents(done);
  }
  constexpr absl::Duration kStep = absl::Milliseconds(10);
  for (absl::Duration elapsed; elapsed < limit; elapsed += kStep) {
    Settle();
    if (done(receiver_->Events())) {
      return true;
    }
    absl::Status status;
    Run([&] { status = harness_->AdvancePlayback(*player_, kStep); });
    if (!status.ok()) {
      ADD_FAILURE() << "advance failed: " << status;
      return false;
    }
  }
  Settle();
  return done(receiver_->Events());
}

absl::Status PortConformanceTest::SeekInBlock(SeekTicket ticket,
                                              MediaTime position) {
  absl::Status status = dispatcher_->AdvanceTicket(ticket);
  if (status.ok()) {
    status = player_->Seek(ticket, position);
  }
  if (status.ok()) {
    ticket_ = ticket;
  }
  return status;
}

absl::Status PortConformanceTest::FlushInBlock(SeekTicket ticket) {
  absl::Status status = dispatcher_->AdvanceTicket(ticket);
  if (status.ok()) {
    status = player_->Flush(ticket);
  }
  if (status.ok()) {
    ticket_ = ticket;
  }
  return status;
}

absl::Status PortConformanceTest::DoSeek(SeekTicket ticket,
                                         MediaTime position) {
  absl::Status status;
  Run([&] { status = SeekInBlock(ticket, position); });
  return status;
}

absl::Status PortConformanceTest::DoFlush(SeekTicket ticket) {
  absl::Status status;
  Run([&] { status = FlushInBlock(ticket); });
  return status;
}

absl::Status PortConformanceTest::Truncate(SeekTicket ticket, uint32_t track_id,
                                           MediaTime from) {
  absl::Status status;
  Run([&] { status = player_->TruncateTrack(ticket, track_id, from); });
  return status;
}

absl::Status PortConformanceTest::WriteSamples(
    uint32_t track_id, std::span<const EncodedSample> samples) {
  absl::Status status;
  Run([&] { status = player_->WriteSamples(ticket_, track_id, samples); });
  return status;
}

std::optional<TimeDelta> PortConformanceTest::TruncationGuard() {
  absl::StatusOr<PortLimits> limits;
  Run([&] { limits = harness_->UnderTest().GetLimits(); });
  if (!limits.ok()) {
    ADD_FAILURE() << "limits failed: " << limits.status();
    return std::nullopt;
  }
  return limits->truncation_guard;
}

bool PortConformanceTest::CreatePaused(const PresentationFixture& fixture) {
  PlayerConfig config;
  config.streams = {fixture.video, fixture.audio};
  config.playback_rate = 0;
  config.allow_preroll = true;
  const absl::Status status = Create(std::move(config));
  if (!status.ok()) {
    ADD_FAILURE() << "create failed: " << status;
  }
  return status.ok();
}

bool PortConformanceTest::PlayToTheEnd(const PresentationFixture& fixture) {
  const uint32_t video = fixture.video.info.track_id;
  const uint32_t audio = fixture.audio.info.track_id;
  if (!EndInput(video) || !EndInput(audio)) {
    return false;
  }
  const absl::Status rate = SetRate(1);
  if (!rate.ok()) {
    ADD_FAILURE() << "rate failed: " << rate;
    return false;
  }
  const SeekTicket ticket = ticket_;
  const bool ended = Elapse(
      fixture, absl::Seconds(30),
      [ticket](const std::vector<PlayerEvent>& events) {
        return std::ranges::any_of(events, [ticket](const PlayerEvent& event) {
          const auto* state = std::get_if<StateChanged>(&event.detail);
          return state != nullptr &&
                 state->state == PlayerState::kEndOfStream &&
                 !state->track_id.has_value() && event.ticket == ticket;
        });
      });
  if (!ended) {
    ADD_FAILURE() << "the player never reported the end of the stream";
    return false;
  }
  const std::optional<PlaybackSnapshot> snapshot = Snapshot();
  if (!snapshot.has_value()) {
    return false;
  }
  EXPECT_GE(snapshot->media_time, fixture.video_end);
  EXPECT_GE(snapshot->media_time, fixture.audio_end);
  return true;
}

std::optional<MediaTime> PortConformanceTest::TakeFrame(MediaTime time,
                                                        FrameFate fate) {
  std::optional<MediaTime> taken;
  Run([&] { taken = harness_->DriveVideoOutput(*player_, time, fate); });
  return taken;
}

void PortConformanceTest::DestroyPlayer() {
  Run([this] {
    if (player_ != nullptr) {
      EXPECT_TRUE(player_->Stop().ok());
    }
    if (dispatcher_ != nullptr) {
      dispatcher_->Stop();
    }
    player_.reset();
  });
}

}
