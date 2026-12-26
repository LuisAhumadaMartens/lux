#include "umbra/pipeline/playback_state_machine.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/status.h"
#include "absl/time/time.h"
#include "fake_port.h"
#include "fake_sample_source.h"
#include "gtest/gtest.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/encryption_info.h"
#include "penumbra/interface/evidence.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/shared_bytes.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/interface/stream_provider.h"
#include "penumbra/interface/task_runner.h"
#include "umbra/base/error_catalogue.h"
#include "umbra/base/error_detail.h"
#include "umbra/base/status.h"
#include "umbra/base/task_runner.h"
#include "umbra/base/test_support/test_task_environment.h"
#include "umbra/base/url_redactor.h"
#include "umbra/observability/metrics.h"
#include "umbra/pipeline/buffer_manager.h"
#include "umbra/pipeline/interstitial_splicer.h"
#include "umbra/pipeline/live_timeline.h"
#include "umbra/pipeline/media_events.h"
#include "umbra/pipeline/memory_profile.h"
#include "umbra/pipeline/picture_info.h"
#include "umbra/pipeline/playback_state.h"
#include "umbra/pipeline/sample_rendition.h"
#include "umbra/pipeline/sample_source.h"
#include "umbra/player/media_state.h"
#include "umbra/player/statistics.h"
#include "umbra/player/tracks.h"

namespace umbra::pipeline {
namespace {

using Names = std::vector<std::string>;
using penumbra::MediaTime;
using penumbra::PlayerState;
using S = PlaybackState;

constexpr uint32_t kVideoTrack = 7;
constexpr uint32_t kAudioTrack = 8;

penumbra::StreamConfig VideoStream() {
  penumbra::StreamConfig config;
  config.info.track_id = kVideoTrack;
  config.info.codec = penumbra::CodecId::kH264;
  config.info.codec_string = "avc1.64001f";
  config.info.time_base = penumbra::Rational::Of(1, 1000);
  penumbra::VideoInfo video;
  video.coded_width = video.display_width = 640;
  video.coded_height = video.display_height = 360;
  config.info.format = video;
  return config;
}

penumbra::StreamConfig AudioStream() {
  auto config = VideoStream();
  config.info.track_id = kAudioTrack;
  config.info.codec = penumbra::CodecId::kAac;
  config.info.format =
      penumbra::AudioInfo{.sample_rate = 48000,
                          .channel_count = 2,
                          .channel_mask = 3,
                          .sample_format = penumbra::SampleFormat::kF32};
  return config;
}

base::ErrorDetail Detail(base::ErrorCode code) {
  const auto* entry = base::FindError(code);
  return {code, entry->category, entry->severity, entry->retryable,
          {},   nullptr};
}

class GatedRunner final : public penumbra::ControlTaskRunner {
 public:
  explicit GatedRunner(std::shared_ptr<penumbra::ControlTaskRunner> inner)
      : inner_(std::move(inner)) {}

  absl::Status PostTask(Task task, absl::Duration delay) override {
    if (refuse) {
      return absl::UnavailableError("the sequence is stopped");
    }
    if (delay ==
        absl::Milliseconds(PlaybackStateMachine::kProgressIntervalMs)) {
      ++progress_posts;
    }
    return inner_->PostTask(std::move(task), delay);
  }

  [[nodiscard]] bool RunsTasksInCurrentSequence() const override {
    return inner_->RunsTasksInCurrentSequence();
  }

  bool refuse = false;
  int progress_posts = 0;

 private:
  std::shared_ptr<penumbra::ControlTaskRunner> inner_;
};

PlaybackStateMachine::SourceFactory NoSource() {
  return []() -> std::unique_ptr<SampleSource> { return nullptr; };
}

class CountingRecorder final : public penumbra::EvidenceRecorder {
 public:
  void Record(const penumbra::EvidenceRecord& record) noexcept override {
    static_cast<void>(record);
    ++records_;
  }

  [[nodiscard]] int64_t NowNs() const noexcept override { return 0; }

  [[nodiscard]] int Records() const { return records_; }

 private:
  int records_ = 0;
};

class CollectingRecorder final : public penumbra::EvidenceRecorder {
 public:
  void Record(const penumbra::EvidenceRecord& record) noexcept override {
    records_.push_back(record);
  }

  [[nodiscard]] int64_t NowNs() const noexcept override { return 0; }

  [[nodiscard]] const std::vector<penumbra::EvidenceRecord>& Records() const {
    return records_;
  }

 private:
  std::vector<penumbra::EvidenceRecord> records_;
};

void ReportRecreate(penumbra::test::FakePlayer* player);

class MachineTest : public ::testing::Test {
 protected:
  MachineTest()
      : control_(std::make_shared<penumbra::test::RunnerAdapter>(
            env_.CreateSequencedTaskRunner(base::TaskPriority::kControl))),
        port_(control_) {
    config_.preroll_ms = 200;
    config_.fetch_batch_samples = 3;
    config_.buffer.forward_goal_ms = 1000;
    config_.buffer.start_threshold_ms = 200;
    config_.buffer.rebuffer_threshold_ms = 200;
    config_.on_transition = [this](const StateTransition& transition) {
      transitions_.push_back(transition);
      edges_.insert({transition.from, transition.to});
    };
    config_.allow_playback = [this] { return allow_playback_; };
  }

  void TearDown() override { Destroy(); }

  void Destroy() {
    Do([this] { machine_.reset(); });
  }

  void Do(std::function<void()> task) {
    ASSERT_TRUE(control_->PostTask(std::move(task), absl::ZeroDuration()).ok());
    env_.RunUntilIdle();
  }

  void Create() {
    Do([this] {
      machine_ =
          std::make_unique<PlaybackStateMachine>(port_, control_, config_);
    });
  }

  void Load(int64_t duration_ms = 3000) {
    source_ = std::make_shared<test::SourceControl>();
    source_->description.streams = {VideoStream(), AudioStream()};
    source_->description.duration = MediaTime::FromMilliseconds(duration_ms);
    Do([this] {
      machine_->Load(
          [this] { return std::make_unique<test::FakeSampleSource>(source_); });
    });
  }

  void Open() {
    Do([this] { source_->CompleteOpen(); });
  }

  penumbra::test::FakePlayer* Fake() { return port_.LatestPlayer(); }

  void Grant(uint32_t track, size_t count = 3) {
    Do([this, track, count] {
      ASSERT_TRUE(Fake()->RequestData(track, count).ok());
    });
  }

  void PortState(PlayerState state,
                 std::optional<uint32_t> track = std::nullopt) {
    Do([this, state, track] {
      ASSERT_TRUE(Fake()->EmitState(state, track).ok());
    });
  }

  void DeliverQueued() {
    Do([this] {
      const std::vector<test::SourceControl::Request> pending =
          std::move(source_->queued);
      source_->queued.clear();
      for (const auto& request : pending) {
        if (request.ticket == source_->seek_ticket) {
          source_->Deliver(request);
        }
      }
    });
  }

  void DeliverAndReady(size_t batches = 1) {
    for (size_t i = 0; i < batches; ++i) {
      DeliverQueued();
    }
    PortState(PlayerState::kReady);
  }

  void DeliverBatch(uint32_t track, size_t count) {
    Do([this, track, count] {
      source_->Deliver({.ticket = Fake()->Ticket(),
                        .track_id = track,
                        .max_samples = count});
    });
  }

  void ToBuffered(size_t batches = 3) {
    Create();
    Load();
    source_->Hold();
    Open();
    for (size_t i = 0; i < batches; ++i) {
      DeliverQueued();
    }
    Feed(batches);
    PortState(PlayerState::kReady);
    Pull();
  }

  std::vector<int64_t> WrittenMs(uint32_t track, size_t from) {
    std::vector<int64_t> starts;
    const auto& samples = Fake()->Samples();
    for (size_t i = from; i < samples.size(); ++i) {
      if (samples[i].track_id == track) {
        starts.push_back(samples[i].pts.value);
      }
    }
    return starts;
  }

  void Inject(
      uint32_t track, int64_t first_ms, std::string_view pattern,
      std::shared_ptr<const SampleRendition> rendition = nullptr,
      std::shared_ptr<const penumbra::StreamInfo> configuration = nullptr) {
    Do([this, track, first_ms, pattern, rendition = std::move(rendition),
        configuration = std::move(configuration)] {
      std::vector<penumbra::EncodedSample> samples;
      for (size_t i = 0; i < pattern.size(); ++i) {
        penumbra::EncodedSample sample;
        sample.track_id = track;
        sample.data = penumbra::SharedBytes::Adopt({1, 2, 3, 4});
        sample.pts = {.value = first_ms + (static_cast<int64_t>(i) * 100),
                      .time_base = penumbra::Rational::Of(1, 1000)};
        sample.duration = {.value = 100,
                           .time_base = penumbra::Rational::Of(1, 1000)};
        sample.key_frame = pattern[i] == 'K';
        if (i == 0) {
          sample.config_change = configuration;
        }
        samples.push_back(std::move(sample));
      }
      if (rendition != nullptr) {
        const std::vector<std::shared_ptr<const SampleRendition>> renditions(
            samples.size(), rendition);
        source_->sink->OnSamplesWithRenditions(source_->seek_ticket, track,
                                               std::move(samples), renditions);
      } else {
        source_->sink->OnSamples(source_->seek_ticket, track,
                                 std::move(samples));
      }
    });
  }

  void TryGrant(uint32_t track, size_t count) {
    Do([this, track, count] {
      static_cast<void>(Fake()->RequestData(track, count));
    });
  }

  void Feed(size_t batches, size_t count = 3) {
    for (size_t i = 0; i < batches; ++i) {
      Grant(kVideoTrack, count);
      Grant(kAudioTrack, count);
    }
  }

  void Preroll(size_t batches = 2) {
    Feed(batches);
    PortState(PlayerState::kReady);
  }

  void StartPlayback() {
    Do([this] {
      machine_->Play([this](const PlayResult& result) {
        play_results_.push_back(result.code);
      });
    });
  }

  void Pause() {
    Do([this] { machine_->Pause(); });
  }

  void PreloadAuto() {
    Do([this] { machine_->SetPreload(player::Preload::kAuto); });
  }

  void Seek(int64_t ms) {
    Do([this, ms] {
      EXPECT_TRUE(machine_->Seek(MediaTime::FromMilliseconds(ms)).ok());
    });
  }

  void FastSeek(int64_t ms) {
    Do([this, ms] {
      EXPECT_TRUE(machine_->FastSeek(MediaTime::FromMilliseconds(ms)).ok());
    });
  }

  void SetMediaTime(int64_t ms) {
    media_ms_ = ms;
    Fake()->SetMediaTime(MediaTime::FromMilliseconds(ms));
  }

  Names Pull() {
    Names names;
    pulled_.clear();
    for (auto& entry : machine_->Events().Drain()) {
      if (auto* event = std::get_if<MediaEvent>(&entry)) {
        names.emplace_back(MediaEventName(event->type));
        pulled_.push_back(*event);
      } else {
        auto& completion = std::get<PlayCompletion>(entry);
        names.push_back(std::string("play:") +
                        ResultName(completion.result.code));
        if (completion.callback) {
          completion.callback(completion.result);
        }
      }
    }
    return names;
  }

  static const char* ResultName(PlayResultCode code) {
    switch (code) {
      case PlayResultCode::kOk:
        return "ok";
      case PlayResultCode::kNotAllowed:
        return "not-allowed";
      case PlayResultCode::kNotSupported:
        return "not-supported";
      case PlayResultCode::kAbort:
        return "abort";
    }
    return "?";
  }

  const MediaEvent& PulledEvent(std::string_view name) const {
    for (const auto& event : pulled_) {
      if (MediaEventName(event.type) == name) {
        return event;
      }
    }
    ADD_FAILURE() << "no pulled event " << name;
    return pulled_.front();
  }

  Names TransitionNames() const {
    Names names;
    for (const auto& transition : transitions_) {
      names.push_back(std::string(PlaybackStateName(transition.from)) + ">" +
                      std::string(PlaybackStateName(transition.to)));
    }
    return names;
  }

  void ToReady() {
    Create();
    Load();
    Open();
    Preroll();
    Pull();
  }

  void ToPlaying() {
    ToReady();
    StartPlayback();
    PortState(PlayerState::kPresenting);
    Pull();
  }

  static LiveTimeline Window(int64_t start_s, int64_t edge_s) {
    return {.window_start = MediaTime::FromSeconds(start_s),
            .edge = MediaTime::FromSeconds(edge_s),
            .target_latency = penumbra::TimeDelta::FromSeconds(6),
            .min_latency = penumbra::TimeDelta::FromSeconds(3),
            .max_latency = penumbra::TimeDelta::FromSeconds(12),
            .min_rate = 0.97,
            .max_rate = 1.03,
            .edge_step = penumbra::TimeDelta::FromSeconds(2),
            .segment_duration = penumbra::TimeDelta::FromSeconds(2),
            .clock_position = std::nullopt};
  }

  void LoadLive(const LivePolicy& policy = {}) {
    Create();
    Do([this, policy] { machine_->SetLivePolicy(policy); });
    Load();
    source_->description.duration = MediaTime::Infinite();
    source_->description.live = Window(0, 20);
    source_->description.start_position = MediaTime::FromSeconds(14);
    source_->first_sample_ms = 14000;
  }

  std::vector<MediaTime> SeeksAfterJoin() {
    std::vector<MediaTime> seeks = Fake()->Seeks();
    if (!seeks.empty()) {
      seeks.erase(seeks.begin());
    }
    return seeks;
  }

  void ToLiveReady(const LivePolicy& policy = {}) {
    LoadLive(policy);
    Open();
    Preroll();
    Pull();
  }

  void ToLivePlaying(const LivePolicy& policy = {}) {
    ToLiveReady(policy);
    StartPlayback();
    PortState(PlayerState::kPresenting);
    SetMediaTime(14000);
    Tick();
    Pull();
  }

  void PublishLive(std::optional<LiveTimeline> timeline) {
    Do([this, timeline] { source_->sink->OnLiveTimelineChanged(timeline); });
  }

  int64_t CurrentMs() {
    int64_t ms = 0;
    Do([this, &ms] { ms = machine_->CurrentTime().InMicroseconds() / 1000; });
    return ms;
  }

  static size_t Count(const Names& names, std::string_view name) {
    return static_cast<size_t>(std::ranges::count(names, name));
  }

  void Stall() {
    source_->Hold();
    SetMediaTime(1200);
    Grant(kVideoTrack);
    Grant(kAudioTrack);
    PortState(PlayerState::kStarved);
  }

  static Names WithoutTimeUpdates(Names names) {
    std::erase(names, "timeupdate");
    std::erase(names, "progress");
    std::erase(names, "suspend");
    return names;
  }

  void Tick() { PortState(PlayerState::kPresenting); }

  std::int64_t Ahead() {
    const auto range = machine_->GetBufferedRange();
    return range.has_value()
               ? (range->end - MediaTime::FromMilliseconds(media_ms_))
                         .InMicroseconds() /
                     1000
               : 0;
  }

  void ToPlayingWithALongBuffer() {
    config_.buffer.forward_goal_ms = 8000;
    config_.buffer.start_threshold_ms = 200;
    config_.buffer.rebuffer_threshold_ms = 4000;
    Create();
    PreloadAuto();
    Load(20000);
    Open();
    PortState(PlayerState::kReady);
    StartPlayback();
    PortState(PlayerState::kPresenting);
    Pull();
    ASSERT_EQ(machine_->GetReadyState(), ReadyState::kHaveEnoughData);
  }

  void ToBuffering() {
    ToPlaying();
    Stall();
  }

  void ToEnded() {
    Create();
    PreloadAuto();
    Load(600);
    Open();
    Preroll();
    StartPlayback();
    PortState(PlayerState::kPresenting);
    Feed(1);
  }

  void Reach(S target) {
    switch (target) {
      case S::kIdle:
        Create();
        break;
      case S::kLoading:
        Create();
        Load();
        break;
      case S::kPrerolling:
        Create();
        Load();
        Open();
        break;
      case S::kReady:
        ToReady();
        break;
      case S::kPlaying:
        ToPlaying();
        break;
      case S::kPaused:
        ToPlaying();
        Pause();
        break;
      case S::kSeeking:
        ToReady();
        Seek(500);
        break;
      case S::kBuffering:
        ToBuffering();
        break;
      case S::kEnded:
        ToEnded();
        break;
      case S::kError:
        Create();
        Load();
        Do([this] {
          source_->FailOpen(Detail(base::ErrorCode::kNetworkRequestFailed));
        });
        break;
    }
    ASSERT_EQ(machine_->GetState(), target) << PlaybackStateName(target);
  }

  base::TestTaskEnvironment env_;
  std::shared_ptr<penumbra::ControlTaskRunner> control_;
  penumbra::test::FakePort port_;
  PlaybackStateMachine::Config config_;
  std::unique_ptr<PlaybackStateMachine> machine_;
  std::shared_ptr<test::SourceControl> source_;
  std::vector<StateTransition> transitions_;
  std::set<std::pair<S, S>> edges_;
  std::vector<MediaEvent> pulled_;
  std::vector<PlayResultCode> play_results_;
  std::int64_t media_ms_ = 0;
  bool allow_playback_ = true;
};

class RejectingControlRunner final : public penumbra::ControlTaskRunner {
 public:
  explicit RejectingControlRunner(
      std::shared_ptr<penumbra::ControlTaskRunner> delegate)
      : delegate_(std::move(delegate)) {}

  absl::Status PostTask([[maybe_unused]] Task task,
                        [[maybe_unused]] absl::Duration delay) override {
    return absl::UnavailableError("control runner rejected task");
  }

  [[nodiscard]] bool RunsTasksInCurrentSequence() const override {
    return delegate_->RunsTasksInCurrentSequence();
  }

 private:
  std::shared_ptr<penumbra::ControlTaskRunner> delegate_;
};

TEST_F(MachineTest, NoSourceResetPostFailureReportsAnError) {
  Do([this] {
    machine_ = std::make_unique<PlaybackStateMachine>(
        port_, std::make_shared<RejectingControlRunner>(control_), config_);
    machine_->Load(nullptr);
  });
  ASSERT_TRUE(machine_->GetError().has_value());
  EXPECT_EQ(machine_->GetError()->detail.code,
            base::ErrorCode::kPlayerInternal);
  EXPECT_EQ(Pull(), Names({"error"}));
}

TEST_F(MachineTest, LoadStartsResourceSelection) {
  Create();
  Load();
  EXPECT_EQ(Pull(), (Names{"loadstart"}));
  EXPECT_EQ(machine_->GetNetworkState(), NetworkState::kLoading);
  EXPECT_EQ(machine_->GetReadyState(), ReadyState::kHaveNothing);
  EXPECT_EQ(machine_->GetState(), S::kLoading);
  EXPECT_TRUE(source_->opened);
  EXPECT_TRUE(machine_->IsPaused());
  EXPECT_TRUE(machine_->GetDuration().is_unknown());
}

TEST_F(MachineTest, LoadDefersResourceSelectionToTheNextControlTask) {
  Create();
  int resolved = 0;
  source_ = std::make_shared<test::SourceControl>();
  Do([this, &resolved] {
    machine_->Load([this, &resolved] {
      ++resolved;
      return std::make_unique<test::FakeSampleSource>(source_);
    });
    EXPECT_EQ(resolved, 0);
    EXPECT_EQ(machine_->GetNetworkState(), NetworkState::kNoSource);
    EXPECT_EQ(machine_->GetReadyState(), ReadyState::kHaveNothing);
    EXPECT_EQ(machine_->GetState(), S::kLoading);
    EXPECT_FALSE(source_->opened);
    EXPECT_TRUE(Pull().empty());
  });
  EXPECT_EQ(resolved, 1);
  EXPECT_EQ(machine_->GetNetworkState(), NetworkState::kLoading);
  EXPECT_TRUE(source_->opened);
  EXPECT_EQ(Pull(), (Names{"loadstart"}));
  EXPECT_EQ(PulledEvent("loadstart").state.network, NetworkState::kLoading);
}

TEST_F(MachineTest, EventsQueuedByTheLoadingTaskPrecedeLoadstart) {
  Create();
  Do([this] {
    machine_->Load(NoSource());
    EXPECT_FALSE(machine_->GetError().has_value());
    EXPECT_TRUE(machine_->SetVolume(0.0).ok());
    EXPECT_TRUE(Pull().empty());
  });
  ASSERT_TRUE(machine_->GetError().has_value());
  EXPECT_EQ(machine_->GetError()->code, MediaErrorCode::kSrcNotSupported);
  EXPECT_EQ(machine_->GetError()->detail.code,
            base::ErrorCode::kCodecUnsupported);
  EXPECT_EQ(machine_->GetNetworkState(), NetworkState::kNoSource);
  EXPECT_EQ(machine_->GetState(), S::kError);
  EXPECT_EQ(Pull(), (Names{"volumechange", "loadstart", "error"}));
  EXPECT_EQ(PulledEvent("volumechange").state.network, NetworkState::kNoSource);
  EXPECT_EQ(PulledEvent("volumechange").state.error, MediaErrorCode::kNone);
  EXPECT_EQ(PulledEvent("loadstart").state.network, NetworkState::kLoading);
  EXPECT_EQ(PulledEvent("error").state.error, MediaErrorCode::kSrcNotSupported);
}

TEST_F(MachineTest, DeliveryIsHeldUntilSelectionRunsThenNotifiedOnce) {
  Create();
  int notifications = 0;
  machine_->Events().SetNotifyHook([&notifications] { ++notifications; });
  source_ = std::make_shared<test::SourceControl>();
  Do([this, &notifications] {
    machine_->Load(
        [this] { return std::make_unique<test::FakeSampleSource>(source_); });
    EXPECT_TRUE(machine_->SetVolume(0.5).ok());
    EXPECT_EQ(notifications, 0);
    EXPECT_TRUE(Pull().empty());
  });
  EXPECT_EQ(notifications, 1);
  EXPECT_EQ(Pull(), (Names{"volumechange", "loadstart"}));
}

TEST_F(MachineTest, ALaterLoadSupersedesAPendingSelection) {
  Create();
  Names resolved;
  source_ = std::make_shared<test::SourceControl>();
  Do([this, &resolved] {
    machine_->Load([this, &resolved] {
      resolved.emplace_back("first");
      return std::make_unique<test::FakeSampleSource>(source_);
    });
    machine_->Load([this, &resolved] {
      resolved.emplace_back("second");
      return std::make_unique<test::FakeSampleSource>(source_);
    });
    EXPECT_EQ(machine_->GetNetworkState(), NetworkState::kNoSource);
    EXPECT_TRUE(Pull().empty());
  });
  EXPECT_EQ(resolved, (Names{"second"}));
  EXPECT_EQ(Pull(), (Names{"emptied", "loadstart"}));
  EXPECT_EQ(machine_->GetNetworkState(), NetworkState::kLoading);
  EXPECT_TRUE(source_->opened);
}

TEST_F(MachineTest, LoadingNothingCancelsAPendingSelection) {
  Create();
  int resolved = 0;
  Do([this, &resolved] {
    machine_->Load([&resolved]() -> std::unique_ptr<SampleSource> {
      ++resolved;
      return nullptr;
    });
    machine_->Load(nullptr);
    EXPECT_EQ(machine_->GetNetworkState(), NetworkState::kNoSource);
    EXPECT_EQ(Pull(), (Names{"emptied"}));
  });
  EXPECT_EQ(resolved, 0);
  EXPECT_EQ(machine_->GetState(), S::kIdle);
  EXPECT_FALSE(machine_->GetError().has_value());
  EXPECT_TRUE(Pull().empty());
}

TEST_F(MachineTest, SourceLoadSupersedesPendingNoSourceReset) {
  Create();
  source_ = std::make_shared<test::SourceControl>();
  Do([this] {
    machine_->Load(nullptr);
    ASSERT_TRUE(control_
                    ->PostTask(
                        [this] {
                          EXPECT_EQ(machine_->GetNetworkState(),
                                    NetworkState::kNoSource);
                        },
                        absl::ZeroDuration())
                    .ok());
    machine_->Load(
        [this] { return std::make_unique<test::FakeSampleSource>(source_); });
  });
  EXPECT_EQ(machine_->GetNetworkState(), NetworkState::kLoading);
  EXPECT_TRUE(source_->opened);
}

TEST_F(MachineTest, ShutdownCancelsAPendingSelection) {
  Create();
  int resolved = 0;
  int notifications = 0;
  machine_->Events().SetNotifyHook([&notifications] { ++notifications; });
  Do([this, &resolved] {
    machine_->Load([&resolved]() -> std::unique_ptr<SampleSource> {
      ++resolved;
      return nullptr;
    });
    EXPECT_TRUE(machine_->SetVolume(0.5).ok());
    EXPECT_TRUE(Pull().empty());
    machine_->Shutdown();
  });
  EXPECT_EQ(resolved, 0);
  EXPECT_EQ(notifications, 0);
  EXPECT_TRUE(machine_->Events().empty());
}

TEST_F(MachineTest, DestroyingTheMachineCancelsAPendingSelection) {
  Create();
  int resolved = 0;
  Do([this, &resolved] {
    machine_->Load([&resolved]() -> std::unique_ptr<SampleSource> {
      ++resolved;
      return nullptr;
    });
    machine_.reset();
  });
  EXPECT_EQ(resolved, 0);
}

TEST_F(MachineTest, UnresolvedResourceFailsEvenWithPreloadNone) {
  Create();
  Do([this] {
    machine_->SetPreload(player::Preload::kNone);
    machine_->Load(NoSource());
  });
  EXPECT_EQ(Pull(), (Names{"loadstart", "error"}));
  ASSERT_TRUE(machine_->GetError().has_value());
  EXPECT_EQ(machine_->GetError()->code, MediaErrorCode::kSrcNotSupported);
  EXPECT_EQ(machine_->GetNetworkState(), NetworkState::kNoSource);
  EXPECT_EQ(machine_->GetState(), S::kError);
}

TEST_F(MachineTest, ARejectedSourceFailsWithItsOwnDetailDespitePreloadNone) {
  Create();
  source_ = std::make_shared<test::SourceControl>();
  source_->rejection = base::ErrorDetail{base::ErrorCode::kNetworkUrlInvalid,
                                         base::ErrorCategory::kNetwork,
                                         base::ErrorSeverity::kFatal,
                                         false,
                                         {},
                                         nullptr};
  Do([this] {
    machine_->SetPreload(player::Preload::kNone);
    machine_->Load(
        [this] { return std::make_unique<test::FakeSampleSource>(source_); });
  });
  EXPECT_EQ(Pull(), (Names{"loadstart", "error"}));
  ASSERT_TRUE(machine_->GetError().has_value());
  EXPECT_EQ(machine_->GetError()->code, MediaErrorCode::kSrcNotSupported);
  EXPECT_EQ(machine_->GetError()->detail.code,
            base::ErrorCode::kNetworkUrlInvalid);
  EXPECT_EQ(machine_->GetNetworkState(), NetworkState::kNoSource);
  EXPECT_FALSE(source_->opened);
}

TEST_F(MachineTest, PlayBeforeSelectionIsRejectedAfterLoadstartAndError) {
  Create();
  Do([this] {
    machine_->Load(NoSource());
    machine_->Play([this](const PlayResult& result) {
      play_results_.push_back(result.code);
    });
    EXPECT_FALSE(machine_->IsPaused());
  });
  EXPECT_EQ(Pull(), (Names{"play", "waiting", "loadstart", "error",
                           "play:not-supported"}));
  EXPECT_EQ(play_results_,
            (std::vector<PlayResultCode>{PlayResultCode::kNotSupported}));
}

TEST_F(MachineTest, PlayBeforeSelectionOpensTheSourceDespitePreloadNone) {
  Create();
  source_ = std::make_shared<test::SourceControl>();
  Do([this] {
    machine_->SetPreload(player::Preload::kNone);
    machine_->Load(
        [this] { return std::make_unique<test::FakeSampleSource>(source_); });
    machine_->Play([](const PlayResult&) {});
    EXPECT_FALSE(source_->opened);
  });
  EXPECT_TRUE(source_->opened);
  EXPECT_EQ(machine_->GetNetworkState(), NetworkState::kLoading);
  EXPECT_EQ(Pull(), (Names{"play", "waiting", "loadstart"}));
}

TEST_F(MachineTest, PreloadNoneStillDefersTheOpenAfterSelection) {
  Create();
  source_ = std::make_shared<test::SourceControl>();
  Do([this] {
    machine_->SetPreload(player::Preload::kNone);
    machine_->Load(
        [this] { return std::make_unique<test::FakeSampleSource>(source_); });
  });
  EXPECT_FALSE(source_->opened);
  EXPECT_EQ(machine_->GetNetworkState(), NetworkState::kIdle);
  EXPECT_EQ(Pull(), (Names{"loadstart", "suspend"}));
  StartPlayback();
  EXPECT_TRUE(source_->opened);
  EXPECT_EQ(machine_->GetNetworkState(), NetworkState::kLoading);
}

TEST_F(MachineTest, ResumingDeferredOpenArmsStallTimer) {
  Create();
  source_ = std::make_shared<test::SourceControl>();
  Do([this] {
    machine_->SetPreload(player::Preload::kNone);
    machine_->Load(
        [this] { return std::make_unique<test::FakeSampleSource>(source_); });
  });
  EXPECT_EQ(Pull(), (Names{"loadstart", "suspend"}));
  Do([this] { machine_->SetPreload(player::Preload::kAuto); });
  ASSERT_TRUE(source_->opened);
  env_.FastForwardBy(absl::Milliseconds(PlaybackStateMachine::kStalledAfterMs));
  EXPECT_EQ(Pull(), (Names{"stalled"}));
}

TEST_F(MachineTest, ProgressTimerOnlyArmsForNewData) {
  const auto gated = std::make_shared<GatedRunner>(control_);
  Do([this, gated] {
    machine_ = std::make_unique<PlaybackStateMachine>(port_, gated, config_);
  });
  Load();
  env_.FastForwardBy(
      absl::Milliseconds(PlaybackStateMachine::kProgressIntervalMs * 2));
  EXPECT_EQ(gated->progress_posts, 0);
  Open();
  Grant(kVideoTrack);
  EXPECT_EQ(gated->progress_posts, 1);
  env_.FastForwardBy(
      absl::Milliseconds(PlaybackStateMachine::kProgressIntervalMs));
  EXPECT_EQ(gated->progress_posts, 1);
  env_.FastForwardBy(
      absl::Milliseconds(PlaybackStateMachine::kProgressIntervalMs));
  EXPECT_EQ(gated->progress_posts, 1);
}

TEST_F(MachineTest, SeekBeforeSelectionBecomesTheDefaultStartPosition) {
  Create();
  source_ = std::make_shared<test::SourceControl>();
  source_->description.streams = {VideoStream(), AudioStream()};
  source_->description.duration = MediaTime::FromMilliseconds(3000);
  Do([this] {
    machine_->Load(
        [this] { return std::make_unique<test::FakeSampleSource>(source_); });
    EXPECT_TRUE(machine_->Seek(MediaTime::FromMilliseconds(1200)).ok());
    EXPECT_EQ(machine_->CurrentTime(), MediaTime::FromMilliseconds(1200));
  });
  EXPECT_EQ(Pull(), (Names{"loadstart"}));
  Open();
  EXPECT_EQ(Fake()->Seeks(),
            (std::vector<MediaTime>{MediaTime::FromMilliseconds(1200)}));
}

TEST_F(MachineTest, LoadFailsWhenSelectionCannotBePosted) {
  const auto gated = std::make_shared<GatedRunner>(control_);
  Do([this, gated] {
    machine_ = std::make_unique<PlaybackStateMachine>(port_, gated, config_);
  });
  int resolved = 0;
  Do([this, gated, &resolved] {
    gated->refuse = true;
    machine_->Load([&resolved]() -> std::unique_ptr<SampleSource> {
      ++resolved;
      return nullptr;
    });
    gated->refuse = false;
    EXPECT_EQ(Pull(), (Names{"error"}));
  });
  EXPECT_EQ(resolved, 0);
  ASSERT_TRUE(machine_->GetError().has_value());
  EXPECT_EQ(machine_->GetError()->code, MediaErrorCode::kSrcNotSupported);
  EXPECT_EQ(machine_->GetError()->detail.code,
            base::ErrorCode::kPlayerInternal);
  EXPECT_EQ(machine_->GetNetworkState(), NetworkState::kNoSource);
}

TEST_F(MachineTest, MetadataFiresDurationChangeThenLoadedMetadata) {
  Create();
  Load();
  Open();
  EXPECT_EQ(Pull(),
            (Names{"loadstart", "durationchange", "resize", "loadedmetadata"}));
  EXPECT_EQ(machine_->GetReadyState(), ReadyState::kHaveMetadata);
  EXPECT_EQ(machine_->GetState(), S::kPrerolling);
  EXPECT_EQ(machine_->GetDuration(), MediaTime::FromSeconds(3));
  EXPECT_EQ(port_.PlayersCreated(), 1);
  EXPECT_EQ(PulledEvent("loadedmetadata").state.ready,
            ReadyState::kHaveMetadata);
  EXPECT_EQ(PulledEvent("loadedmetadata").state.network,
            NetworkState::kLoading);
  EXPECT_EQ(PulledEvent("durationchange").state.ready,
            ReadyState::kHaveNothing);
  EXPECT_EQ(PulledEvent("durationchange").state.duration,
            MediaTime::FromSeconds(3));
}

TEST_F(MachineTest, PrerollReachesEnoughDataInSpecOrder) {
  Create();
  Load();
  Open();
  Preroll();
  EXPECT_EQ(Pull(),
            (Names{"loadstart", "durationchange", "resize", "loadedmetadata",
                   "loadeddata", "canplay", "canplaythrough"}));
  EXPECT_EQ(machine_->GetReadyState(), ReadyState::kHaveEnoughData);
  EXPECT_EQ(machine_->GetState(), S::kReady);
  EXPECT_EQ(PulledEvent("canplay").state.ready, ReadyState::kHaveEnoughData);
  EXPECT_EQ(PulledEvent("canplaythrough").state.ready,
            ReadyState::kHaveEnoughData);
  EXPECT_EQ(Fake()->Rates(), (std::vector<double>{0.0}));
}

TEST_F(MachineTest, FutureDataAloneDoesNotFireCanPlayThrough) {
  Create();
  Load();
  source_->Hold();
  Open();
  DeliverQueued();
  PortState(PlayerState::kReady);
  EXPECT_EQ(Pull(), (Names{"loadstart", "durationchange", "resize",
                           "loadedmetadata", "loadeddata", "canplay"}));
  EXPECT_EQ(machine_->GetReadyState(), ReadyState::kHaveFutureData);
  DeliverQueued();
  EXPECT_EQ(Pull(), (Names{"canplaythrough"}));
}

TEST_F(MachineTest, NoDataBeforePortReportsReady) {
  Create();
  Load();
  Open();
  Feed(2);
  EXPECT_EQ(machine_->GetReadyState(), ReadyState::kHaveMetadata);
  PortState(PlayerState::kReady);
  EXPECT_EQ(machine_->GetReadyState(), ReadyState::kHaveEnoughData);
}

TEST_F(MachineTest, ReadyStateIsTheMinimumOverSelectedTracks) {
  Create();
  Load();
  source_->Hold();
  Open();
  DeliverBatch(kVideoTrack, 3);
  DeliverBatch(kVideoTrack, 3);
  DeliverBatch(kAudioTrack, 1);
  PortState(PlayerState::kReady);
  EXPECT_EQ(machine_->GetReadyState(), ReadyState::kHaveCurrentData);
  DeliverBatch(kAudioTrack, 2);
  EXPECT_EQ(machine_->GetReadyState(), ReadyState::kHaveFutureData);
  DeliverBatch(kAudioTrack, 3);
  EXPECT_EQ(machine_->GetReadyState(), ReadyState::kHaveEnoughData);
}

TEST_F(MachineTest, ZeroPrerollNeedsOnlyThePortToBeReady) {
  config_.preroll_ms = 0;
  Create();
  Load();
  Open();
  Preroll(1);
  EXPECT_EQ(Pull(),
            (Names{"loadstart", "durationchange", "resize", "loadedmetadata",
                   "loadeddata", "canplay", "canplaythrough"}));
}

TEST_F(MachineTest, TheFillLoopRequestsOneBatchPerTrackWithTheTicket) {
  Create();
  Load();
  source_->Hold();
  Open();
  ASSERT_EQ(source_->requests.size(), 2);
  EXPECT_EQ(source_->requests[0].ticket, 1);
  EXPECT_EQ(source_->requests[0].track_id, kVideoTrack);
  EXPECT_EQ(source_->requests[0].max_samples, 3);
  EXPECT_EQ(source_->requests[1].track_id, kAudioTrack);
  EXPECT_EQ(source_->requests[1].max_samples, 3);
}

TEST_F(MachineTest, UnsolicitedSamplesAreIgnored) {
  Create();
  Load();
  Open();
  Do([this] {
    source_->sink->OnSamples(2, kVideoTrack, {penumbra::EncodedSample{}});
  });
  EXPECT_TRUE(Fake()->Samples().empty());
}

TEST_F(MachineTest, SourceGrantAcceptsOneFullBatch) {
  Create();
  Load();
  Open();
  Grant(kVideoTrack, 3);
  EXPECT_EQ(Fake()->Samples().size(), 3);
  EXPECT_FALSE(machine_->GetError().has_value());
}

TEST_F(MachineTest, SmallerBatchesAreStoredAndServedAsGrantsArrive) {
  Create();
  Load();
  source_->Hold();
  Open();
  DeliverBatch(kVideoTrack, 1);
  Grant(kVideoTrack, 3);
  ASSERT_EQ(Fake()->Samples().size(), 1);
  DeliverBatch(kVideoTrack, 2);
  EXPECT_EQ(Fake()->Samples().size(), 1);
  Grant(kVideoTrack, 1);
  ASSERT_EQ(Fake()->Samples().size(), 2);
  Grant(kVideoTrack, 1);
  ASSERT_EQ(Fake()->Samples().size(), 3);
  EXPECT_EQ(Fake()->Samples()[0].pts.value, 0);
  EXPECT_EQ(Fake()->Samples()[1].pts.value, 100);
  EXPECT_EQ(Fake()->Samples()[2].pts.value, 200);
  EXPECT_FALSE(machine_->GetError().has_value());
}

penumbra::EncodedSample EncryptedVideoSample(int64_t pts_ms, uint8_t fill) {
  penumbra::EncodedSample sample;
  sample.track_id = kVideoTrack;
  sample.data = penumbra::SharedBytes::Adopt({fill, fill, fill, fill});
  sample.pts = {.value = pts_ms, .time_base = penumbra::Rational::Of(1, 1000)};
  sample.duration = {.value = 100,
                     .time_base = penumbra::Rational::Of(1, 1000)};
  sample.key_frame = true;
  sample.encryption =
      penumbra::EncryptionInfo{.scheme = penumbra::EncryptionScheme::kCenc,
                               .key_id = {},
                               .iv = std::vector<uint8_t>(8, 1),
                               .subsamples = {},
                               .pattern = std::nullopt};
  return sample;
}

TEST_F(MachineTest, EncryptedSamplesAreDecryptedBeforeTheyReachThePort) {
  Create();
  Load();
  source_->Hold();
  Open();
  int calls = 0;
  Do([this, &calls] {
    machine_->SetSampleDecryptor([&calls](penumbra::EncodedSample& sample) {
      ++calls;
      sample.data = penumbra::SharedBytes::Adopt({9, 9});
      sample.encryption.reset();
      return absl::OkStatus();
    });
    std::vector<penumbra::EncodedSample> samples;
    samples.push_back(EncryptedVideoSample(0, 1));
    samples.push_back(EncryptedVideoSample(100, 2));
    samples.back().encryption.reset();
    source_->sink->OnSamples(source_->seek_ticket, kVideoTrack,
                             std::move(samples));
  });
  Grant(kVideoTrack, 3);
  ASSERT_EQ(Fake()->Samples().size(), 2);
  EXPECT_EQ(calls, 1);
  EXPECT_FALSE(Fake()->Samples()[0].encryption.has_value());
  EXPECT_EQ(Fake()->Samples()[0].data.size(), 2);
  EXPECT_EQ(Fake()->Samples()[1].data.size(), 4);
  EXPECT_FALSE(machine_->GetError().has_value());
}

TEST_F(MachineTest, KeyGateHoldsEncryptedSamplesUntilTheKeyArrives) {
  Create();
  Load();
  source_->Hold();
  Open();
  bool has_key = false;
  Do([this, &has_key] {
    machine_->SetSampleDecryptor([](penumbra::EncodedSample& sample) {
      sample.encryption.reset();
      return absl::OkStatus();
    });
    machine_->SetSampleKeyGate(
        [&has_key](const penumbra::EncodedSample& sample) {
          return has_key || !sample.encryption.has_value();
        });
    std::vector<penumbra::EncodedSample> samples;
    samples.push_back(EncryptedVideoSample(0, 1));
    samples.push_back(EncryptedVideoSample(100, 2));
    source_->sink->OnSamples(source_->seek_ticket, kVideoTrack,
                             std::move(samples));
  });
  Grant(kVideoTrack, 3);
  EXPECT_TRUE(Fake()->Samples().empty());
  EXPECT_FALSE(machine_->GetError().has_value());
  Do([this, &has_key] {
    has_key = true;
    machine_->OnDecryptionKeysChanged();
  });
  ASSERT_EQ(Fake()->Samples().size(), 2);
  EXPECT_FALSE(Fake()->Samples()[0].encryption.has_value());
  EXPECT_EQ(Fake()->Samples()[1].pts.value, 100);
  EXPECT_FALSE(machine_->GetError().has_value());
}

TEST_F(MachineTest, LicenceFailuresAreFatal) {
  Create();
  Load();
  Open();
  Do([this] {
    machine_->FailDecryption({base::ErrorCode::kDrmLicenseDenied,
                              base::ErrorCategory::kDrm,
                              base::ErrorSeverity::kFatal,
                              false,
                              {{"reason", "denied"}},
                              nullptr});
  });
  ASSERT_TRUE(machine_->GetError().has_value());
  EXPECT_EQ(machine_->GetError()->detail.code,
            base::ErrorCode::kDrmLicenseDenied);
  EXPECT_EQ(machine_->GetState(), S::kError);
}

TEST_F(MachineTest, WithoutADecryptorThePortSeesTheEncryptedSample) {
  Create();
  Load();
  source_->Hold();
  Open();
  Do([this] {
    std::vector<penumbra::EncodedSample> samples;
    samples.push_back(EncryptedVideoSample(0, 1));
    source_->sink->OnSamples(source_->seek_ticket, kVideoTrack,
                             std::move(samples));
  });
  Grant(kVideoTrack, 3);
  ASSERT_TRUE(machine_->GetError().has_value());
  EXPECT_NE(machine_->GetError()->detail.code,
            base::ErrorCode::kDrmBackendOperationFailed);
  EXPECT_NE(machine_->GetError()->detail.code,
            base::ErrorCode::kDrmConfigurationUnsupported);
  EXPECT_EQ(port_.ActivePlayers(), 0);
}

TEST_F(MachineTest, DecryptionFailuresAreFatalDrmErrors) {
  const std::vector<std::pair<absl::Status, base::ErrorCode>> cases = {
      {absl::NotFoundError("no key"),
       base::ErrorCode::kDrmBackendOperationFailed},
      {absl::InvalidArgumentError("bad key list"),
       base::ErrorCode::kDrmConfigurationUnsupported},
      {absl::FailedPreconditionError("no cipher"),
       base::ErrorCode::kDrmConfigurationUnsupported}};
  for (const auto& [failure, code] : cases) {
    Destroy();
    Create();
    Load();
    source_->Hold();
    Open();
    Do([this, failure] {
      machine_->SetSampleDecryptor(
          [failure](penumbra::EncodedSample&) { return failure; });
      std::vector<penumbra::EncodedSample> samples;
      samples.push_back(EncryptedVideoSample(0, 1));
      source_->sink->OnSamples(source_->seek_ticket, kVideoTrack,
                               std::move(samples));
    });
    Do([this] { static_cast<void>(Fake()->RequestData(kVideoTrack, 3)); });
    ASSERT_TRUE(machine_->GetError().has_value()) << failure;
    EXPECT_EQ(machine_->GetError()->detail.code, code) << failure;
    EXPECT_EQ(machine_->GetError()->detail.context.at("track"),
              std::to_string(kVideoTrack));
    EXPECT_EQ(machine_->GetState(), S::kError);
  }
}

TEST_F(MachineTest, SourceBatchExceedingTheRequestIsAnError) {
  Create();
  Load();
  source_->Hold();
  Open();
  DeliverBatch(kVideoTrack, 2);
  DeliverBatch(kVideoTrack, 2);
  EXPECT_TRUE(machine_->GetError().has_value());
}

TEST_F(MachineTest, PartialSourceGrantFlushesBeforeEndOfStream) {
  Create();
  Load(200);
  Open();
  Grant(kVideoTrack, 3);
  EXPECT_EQ(Fake()->Samples().size(), 2);
  EXPECT_FALSE(machine_->GetError().has_value());
  Grant(kVideoTrack, 3);
  EXPECT_FALSE(machine_->GetError().has_value());
}

TEST_F(MachineTest, StoredSamplesDrainBeforeEndOfStream) {
  Create();
  Load();
  source_->Hold();
  Open();
  DeliverBatch(kVideoTrack, 1);
  DeliverBatch(kVideoTrack, 2);
  Do([this] { source_->sink->OnEndOfStream(1, kVideoTrack); });
  Grant(kVideoTrack, 1);
  ASSERT_EQ(Fake()->Samples().size(), 1);
  Grant(kVideoTrack, 4);
  ASSERT_EQ(Fake()->Samples().size(), 3);
  for (size_t i = 0; i < 3; ++i) {
    EXPECT_EQ(Fake()->Samples()[i].pts.value, static_cast<int64_t>(i) * 100);
  }
  Grant(kVideoTrack, 1);
  EXPECT_FALSE(machine_->GetError().has_value());
  Do([this] { EXPECT_FALSE(Fake()->RequestData(kVideoTrack, 1).ok()); });
}

TEST_F(MachineTest, AGrantIsServedWhenTheNextBatchArrives) {
  Create();
  Load();
  source_->Hold();
  Open();
  Grant(kVideoTrack, 3);
  EXPECT_TRUE(Fake()->Samples().empty());
  DeliverBatch(kVideoTrack, 3);
  ASSERT_EQ(Fake()->Samples().size(), 3);
  EXPECT_FALSE(machine_->GetError().has_value());
}

TEST_F(MachineTest, SeekDiscardsPartialSourceGrant) {
  Create();
  Load();
  Open();
  source_->Hold();
  Grant(kVideoTrack, 3);
  Do([this] {
    source_->Deliver({.ticket = 1, .track_id = kVideoTrack, .max_samples = 1});
  });
  Do([this] {
    source_->Deliver({.ticket = 1, .track_id = kVideoTrack, .max_samples = 1});
  });
  Seek(2000);
  Do([this] {
    source_->sink->OnSamples(1, kVideoTrack, {penumbra::EncodedSample{}});
  });
  EXPECT_TRUE(Fake()->Samples().empty());
  Grant(kVideoTrack, 2);
  Do([this] {
    source_->Deliver({.ticket = 2, .track_id = kVideoTrack, .max_samples = 2});
  });
  ASSERT_EQ(Fake()->Samples().size(), 2);
  EXPECT_EQ(Fake()->Samples()[0].pts.value, 2000);
}

TEST_F(MachineTest, PlayAfterPrerollFiresPlayThenPlayingThenResolves) {
  ToReady();
  StartPlayback();
  EXPECT_EQ(Pull(), (Names{"play", "playing", "play:ok"}));
  EXPECT_EQ(play_results_, (std::vector<PlayResultCode>{PlayResultCode::kOk}));
  EXPECT_FALSE(machine_->IsPaused());
  EXPECT_EQ(machine_->GetState(), S::kPlaying);
  EXPECT_EQ(Fake()->Rates(), (std::vector<double>{0.0, 1.0}));
  EXPECT_FALSE(PulledEvent("play").state.paused);
}

TEST_F(MachineTest, PlayBeforeDataWaitsThenPlaysAtFutureData) {
  Create();
  Load();
  Open();
  StartPlayback();
  EXPECT_EQ(Pull(), (Names{"loadstart", "durationchange", "resize",
                           "loadedmetadata", "play", "waiting"}));
  EXPECT_EQ(machine_->GetState(), S::kPrerolling);
  Preroll();
  EXPECT_EQ(Pull(), (Names{"loadeddata", "canplay", "playing", "play:ok",
                           "canplaythrough"}));
  EXPECT_EQ(machine_->GetState(), S::kPlaying);
  EXPECT_EQ(Fake()->Rates(), (std::vector<double>{0.0, 1.0}));
}

TEST_F(MachineTest, PlayWhilePlayingResolvesWithoutEvents) {
  ToPlaying();
  StartPlayback();
  EXPECT_EQ(Pull(), (Names{"play:ok"}));
}

TEST_F(MachineTest, MemoryPressureDegradesQualityWithoutStoppingPlayback) {
  ToPlaying();
  EXPECT_TRUE(
      port_.SignalMemoryPressure(penumbra::MemoryPressure::kModerate).ok());
  env_.RunUntilIdle();
  Do([this] {
    EXPECT_EQ(machine_->GetState(), PlaybackState::kPlaying);
    EXPECT_EQ(machine_->MaxVideoHeight(), 720);
  });

  EXPECT_TRUE(
      port_.SignalMemoryPressure(penumbra::MemoryPressure::kCritical).ok());
  env_.RunUntilIdle();
  Do([this] {
    EXPECT_EQ(machine_->GetState(), PlaybackState::kPlaying);
    EXPECT_EQ(machine_->MaxVideoHeight(), 480);
  });

  EXPECT_TRUE(
      port_.SignalMemoryPressure(penumbra::MemoryPressure::kNormal).ok());
  env_.RunUntilIdle();
  Do([this] {
    EXPECT_EQ(machine_->GetState(), PlaybackState::kPlaying);
    EXPECT_EQ(machine_->MaxVideoHeight(), 1080);
  });
}

TEST_F(MachineTest, PauseFiresTimeUpdateThenPause) {
  ToPlaying();
  Pause();
  EXPECT_EQ(Pull(), (Names{"timeupdate", "pause"}));
  EXPECT_TRUE(machine_->IsPaused());
  EXPECT_EQ(machine_->GetState(), S::kPaused);
  EXPECT_EQ(Fake()->Rates().back(), 0.0);
  EXPECT_TRUE(PulledEvent("pause").state.paused);
}

TEST_F(MachineTest, PauseWhilePausedFiresNothing) {
  ToReady();
  Pause();
  EXPECT_TRUE(Pull().empty());
}

void RequestPlayback(penumbra::test::FakePlayer* player,
                     penumbra::PlaybackRequest request) {
  ASSERT_TRUE(player->RequestPlayback(request).ok());
}

TEST_F(MachineTest, APortPauseRequestPausesAndFiresPause) {
  ToPlaying();
  Do([this] { RequestPlayback(Fake(), penumbra::PlaybackRequest::kPause); });
  EXPECT_EQ(Pull(), (Names{"timeupdate", "pause"}));
  EXPECT_TRUE(machine_->IsPaused());
  EXPECT_EQ(Fake()->Rates().back(), 0.0);
}

TEST_F(MachineTest, APortResumeRequestResumesAPlayerThePortPaused) {
  ToPlaying();
  Do([this] { RequestPlayback(Fake(), penumbra::PlaybackRequest::kPause); });
  Pull();
  Do([this] { RequestPlayback(Fake(), penumbra::PlaybackRequest::kResume); });
  EXPECT_EQ(Pull(), (Names{"play", "playing"}));
  EXPECT_FALSE(machine_->IsPaused());
  EXPECT_EQ(Fake()->Rates().back(), 1.0);
}

TEST_F(MachineTest, APortResumeRequestWithoutAPortPauseDoesNothing) {
  ToReady();
  Do([this] { RequestPlayback(Fake(), penumbra::PlaybackRequest::kResume); });
  EXPECT_TRUE(Pull().empty());
  EXPECT_TRUE(machine_->IsPaused());
}

TEST_F(MachineTest, APortPauseRequestWhilePausedDoesNotArmAResume) {
  ToReady();
  Do([this] {
    RequestPlayback(Fake(), penumbra::PlaybackRequest::kPause);
    RequestPlayback(Fake(), penumbra::PlaybackRequest::kResume);
  });
  EXPECT_TRUE(Pull().empty());
  EXPECT_TRUE(machine_->IsPaused());
}

TEST_F(MachineTest, APauseByThePageCancelsAPortResume) {
  ToPlaying();
  Do([this] { RequestPlayback(Fake(), penumbra::PlaybackRequest::kPause); });
  Pull();
  Pause();
  Do([this] { RequestPlayback(Fake(), penumbra::PlaybackRequest::kResume); });
  EXPECT_TRUE(Pull().empty());
  EXPECT_TRUE(machine_->IsPaused());
}

TEST_F(MachineTest, APlayByThePageCancelsAPortResume) {
  ToPlaying();
  Do([this] { RequestPlayback(Fake(), penumbra::PlaybackRequest::kPause); });
  Pull();
  StartPlayback();
  Pull();
  Pause();
  Pull();
  Do([this] { RequestPlayback(Fake(), penumbra::PlaybackRequest::kResume); });
  EXPECT_TRUE(Pull().empty());
  EXPECT_TRUE(machine_->IsPaused());
}

TEST_F(MachineTest, APortPauseRequestRejectsAPendingPlayWithAbort) {
  Create();
  Load();
  Open();
  StartPlayback();
  Pull();
  Do([this] { RequestPlayback(Fake(), penumbra::PlaybackRequest::kPause); });
  EXPECT_EQ(Pull(), (Names{"timeupdate", "pause", "play:abort"}));
}

TEST_F(MachineTest, ALoadForgetsAPendingPortResume) {
  ToPlaying();
  Do([this] { RequestPlayback(Fake(), penumbra::PlaybackRequest::kPause); });
  Pull();
  Load();
  Open();
  Preroll();
  Do([this] { RequestPlayback(Fake(), penumbra::PlaybackRequest::kResume); });
  EXPECT_TRUE(machine_->IsPaused());
}

TEST_F(MachineTest, ThePlayerIsCreatedWithTheAudioSessionSettings) {
  Create();
  Do([this] {
    machine_->SetAudioSessionSettings(
        {.manage = false,
         .category = penumbra::AudioSessionCategory::kAmbient,
         .mode = penumbra::AudioSessionMode::kSpokenAudio,
         .route_sharing_policy = penumbra::AudioRouteSharingPolicy::kDefault,
         .resume_after_interruption = false,
         .pause_on_route_loss = false});
  });
  Load();
  Open();
  EXPECT_FALSE(Fake()->Config().audio_session.manage);
  EXPECT_EQ(Fake()->Config().audio_session.category,
            penumbra::AudioSessionCategory::kAmbient);
  EXPECT_EQ(Fake()->Config().audio_session.mode,
            penumbra::AudioSessionMode::kSpokenAudio);
  EXPECT_EQ(Fake()->Config().audio_session.route_sharing_policy,
            penumbra::AudioRouteSharingPolicy::kDefault);
  EXPECT_FALSE(Fake()->Config().audio_session.resume_after_interruption);
  EXPECT_FALSE(Fake()->Config().audio_session.pause_on_route_loss);
  EXPECT_TRUE(Fake()->AudioSessionUpdates().empty());
}

TEST_F(MachineTest, ThePlayerIsCreatedWithTheEnqueueAhead) {
  Create();
  Do([this] {
    machine_->SetEnqueueAhead(penumbra::TimeDelta::FromMilliseconds(1500));
  });
  Load();
  Open();
  EXPECT_EQ(Fake()->Config().enqueue_ahead,
            std::optional(penumbra::TimeDelta::FromMilliseconds(1500)));
}

TEST_F(MachineTest, AnUnsetEnqueueAheadLeavesThePortDefault) {
  ToReady();
  EXPECT_FALSE(Fake()->Config().enqueue_ahead.has_value());
}

TEST_F(MachineTest, AudioSessionSettingChangesReachAnOpenPlayerOnce) {
  ToReady();
  Do([this] {
    machine_->SetAudioSessionSettings(penumbra::AudioSessionSettings{});
  });
  EXPECT_TRUE(Fake()->AudioSessionUpdates().empty());
  penumbra::AudioSessionSettings changed;
  changed.resume_after_interruption = false;
  Do([this, changed] {
    machine_->SetAudioSessionSettings(changed);
    machine_->SetAudioSessionSettings(changed);
  });
  EXPECT_EQ(Fake()->AudioSessionUpdates(),
            (std::vector<penumbra::AudioSessionSettings>{changed}));
}

TEST_F(MachineTest, PauseRejectsPendingPlayWithAbort) {
  Create();
  Load();
  Open();
  StartPlayback();
  Pull();
  Pause();
  EXPECT_EQ(Pull(), (Names{"timeupdate", "pause", "play:abort"}));
  EXPECT_EQ(play_results_,
            (std::vector<PlayResultCode>{PlayResultCode::kAbort}));
}

TEST_F(MachineTest, AutoplayStartsAtEnoughData) {
  Create();
  Do([this] { machine_->SetAutoplay(true); });
  Load();
  Open();
  Preroll();
  EXPECT_EQ(Pull(), (Names{"loadstart", "durationchange", "resize",
                           "loadedmetadata", "loadeddata", "canplay",
                           "canplaythrough", "play", "playing"}));
  EXPECT_FALSE(machine_->IsPaused());
  EXPECT_EQ(machine_->GetState(), S::kPlaying);
}

TEST_F(MachineTest, PlayOrPauseDisablesAutoplay) {
  Create();
  Do([this] { machine_->SetAutoplay(true); });
  Load();
  Open();
  Pause();
  Pull();
  Preroll();
  EXPECT_EQ(Pull(), (Names{"loadeddata", "canplay", "canplaythrough"}));
  EXPECT_TRUE(machine_->IsPaused());
}

TEST_F(MachineTest, PolicyCanRefusePlayback) {
  allow_playback_ = false;
  ToReady();
  StartPlayback();
  EXPECT_EQ(Pull(), (Names{"play:not-allowed"}));
  EXPECT_TRUE(machine_->IsPaused());
  EXPECT_EQ(play_results_,
            (std::vector<PlayResultCode>{PlayResultCode::kNotAllowed}));
}

TEST_F(MachineTest, PolicyBlocksAutoplay) {
  allow_playback_ = false;
  Create();
  Do([this] { machine_->SetAutoplay(true); });
  Load();
  Open();
  Preroll();
  EXPECT_TRUE(machine_->IsPaused());
}

TEST_F(MachineTest, LifecycleTransitionsFollowTheTable) {
  ToReady();
  StartPlayback();
  Pause();
  EXPECT_EQ(TransitionNames(),
            (Names{"idle>loading", "loading>prerolling", "prerolling>ready",
                   "ready>playing", "playing>paused"}));
}

TEST_F(MachineTest, SourcePlaybackPositionFollowsThePortClockAndPause) {
  ToPlaying();
  const auto sink = source_->sink;
  const auto ticket = Fake()->Ticket();
  Do([&] {
    Fake()->SetMediaTime(MediaTime::FromMilliseconds(100));
    EXPECT_EQ(sink->PlaybackPosition(ticket), MediaTime::FromMilliseconds(100));
    ASSERT_TRUE(Fake()->Advance(absl::Milliseconds(300)).ok());
    EXPECT_EQ(sink->PlaybackPosition(ticket), MediaTime::FromMilliseconds(400));
  });
  Pause();
  Do([&] {
    ASSERT_TRUE(Fake()->Advance(absl::Seconds(2)).ok());
    EXPECT_EQ(sink->PlaybackPosition(ticket), MediaTime::FromMilliseconds(400));
    Fake()->SetMediaTime(MediaTime::Unknown());
    EXPECT_FALSE(sink->PlaybackPosition(ticket).has_value());
  });
}

TEST_F(MachineTest, ThePositionNeverPassesTheDurationWhenAPortClockOvershoots) {
  ToPlaying();
  SetMediaTime(3500);
  MediaTime current_time;
  Do([this, &current_time] { current_time = machine_->CurrentTime(); });
  EXPECT_EQ(current_time, MediaTime::FromMilliseconds(3000));
}

TEST_F(MachineTest, SourcePlaybackPositionInvalidatesSeeksAndOldSources) {
  ToReady();
  const auto old_sink = source_->sink;
  const auto old_ticket = Fake()->Ticket();
  Do([&] {
    Fake()->SetMediaTime(MediaTime::FromMilliseconds(200));
    ASSERT_EQ(old_sink->PlaybackPosition(old_ticket),
              MediaTime::FromMilliseconds(200));
    ASSERT_TRUE(machine_->Seek(MediaTime::FromMilliseconds(1000)).ok());
    EXPECT_FALSE(old_sink->PlaybackPosition(old_ticket).has_value());
    EXPECT_FALSE(old_sink->PlaybackPosition(Fake()->Ticket()).has_value());
  });
  Preroll(1);
  Do([&] {
    Fake()->SetMediaTime(MediaTime::FromMilliseconds(1100));
    EXPECT_FALSE(old_sink->PlaybackPosition(old_ticket).has_value());
    EXPECT_EQ(old_sink->PlaybackPosition(Fake()->Ticket()),
              MediaTime::FromMilliseconds(1100));
  });
  Load();
  Do([&] { EXPECT_FALSE(old_sink->PlaybackPosition(old_ticket).has_value()); });
}

TEST_F(MachineTest, SourcePlaybackRateIsZeroWhilePausedAndFollowsTheRate) {
  ToPlaying();
  const auto sink = source_->sink;
  const auto ticket = Fake()->Ticket();
  Do([&] {
    EXPECT_EQ(sink->PlaybackRate(ticket), 1.0);
    ASSERT_TRUE(machine_->SetPlaybackRate(2.0).ok());
    EXPECT_EQ(sink->PlaybackRate(ticket), 2.0);
    EXPECT_FALSE(sink->PlaybackRate(ticket + 1).has_value());
  });
  Pause();
  Do([&] { EXPECT_EQ(sink->PlaybackRate(ticket), 0.0); });
}

TEST_F(MachineTest, StarvationDuringPlaybackIsReportedToTheSourceOnce) {
  ToPlaying();
  const auto sink = source_->sink;
  const auto ticket = Fake()->Ticket();
  Do([&] { EXPECT_FALSE(sink->TakeBufferStarvation(ticket)); });
  Stall();
  Do([&] {
    EXPECT_FALSE(sink->TakeBufferStarvation(ticket + 1));
    EXPECT_TRUE(sink->TakeBufferStarvation(ticket));
    EXPECT_FALSE(sink->TakeBufferStarvation(ticket));
  });
}

TEST_F(MachineTest, SeekingIntoUnbufferedMediaIsNotStarvation) {
  ToPlaying();
  const auto sink = source_->sink;
  Seek(5000);
  Do([&] { EXPECT_FALSE(sink->TakeBufferStarvation(Fake()->Ticket())); });
  Pull();
  Do([&] { EXPECT_FALSE(sink->TakeBufferStarvation(Fake()->Ticket())); });
}

TEST_F(MachineTest, SeekWhilePausedFiresSeekingTimeUpdateSeekedCanPlay) {
  ToReady();
  source_->Hold();
  Seek(2000);
  EXPECT_EQ(Pull(), (Names{"seeking"}));
  EXPECT_TRUE(machine_->IsSeeking());
  EXPECT_EQ(machine_->GetState(), S::kSeeking);
  EXPECT_EQ(machine_->GetReadyState(), ReadyState::kHaveMetadata);
  EXPECT_EQ(PulledEvent("seeking").state.current_time,
            MediaTime::FromMilliseconds(2000));
  EXPECT_EQ(Fake()->Seeks(),
            (std::vector<MediaTime>{MediaTime::FromMilliseconds(2000)}));
  EXPECT_EQ(source_->seeks,
            (std::vector<MediaTime>{MediaTime::FromMilliseconds(2000)}));
  DeliverAndReady();
  EXPECT_EQ(Pull(), (Names{"timeupdate", "seeked", "canplay"}));
  EXPECT_FALSE(machine_->IsSeeking());
  EXPECT_EQ(machine_->GetState(), S::kPaused);
  EXPECT_FALSE(PulledEvent("seeked").state.seeking);
}

TEST_F(MachineTest,
       AccurateSeekDecodesFromPreviousKeyframeAndTargetsExactTime) {
  Create();
  Load();
  source_->keyframe_interval_ms = 1000;
  Open();
  Preroll();
  Seek(1600);
  EXPECT_EQ(Fake()->Seeks().back(), MediaTime::FromMilliseconds(1600));
  EXPECT_EQ(source_->seeks.back(), MediaTime::FromMilliseconds(1000));
}

TEST_F(MachineTest, FastSeekUsesPreviousKeyframeByDefault) {
  Create();
  Load();
  source_->keyframe_interval_ms = 1000;
  Open();
  Preroll();
  FastSeek(1600);
  EXPECT_EQ(Fake()->Seeks().back(), MediaTime::FromMilliseconds(1000));
  EXPECT_EQ(source_->seeks.back(), MediaTime::FromMilliseconds(1000));
  MediaTime current_time;
  Do([this, &current_time] { current_time = machine_->CurrentTime(); });
  EXPECT_EQ(current_time, MediaTime::FromMilliseconds(1000));
}

TEST_F(MachineTest, FastSeekCanUseNearestKeyframe) {
  config_.fast_seek_snap = FastSeekSnap::kNearest;
  Create();
  Load();
  source_->keyframe_interval_ms = 1000;
  Open();
  Preroll();
  FastSeek(1600);
  EXPECT_EQ(Fake()->Seeks().back(), MediaTime::FromMilliseconds(2000));
  EXPECT_EQ(source_->seeks.back(), MediaTime::FromMilliseconds(2000));
  MediaTime current_time;
  Do([this, &current_time] { current_time = machine_->CurrentTime(); });
  EXPECT_EQ(current_time, MediaTime::FromMilliseconds(2000));
}

TEST_F(MachineTest, FastSeekWaitsForASourceThatScansForTheKeyFrame) {
  Create();
  Load();
  source_->keyframe_interval_ms = 1000;
  source_->scans_for_access_points = true;
  Open();
  Preroll();
  Pull();
  const size_t port_seeks = Fake()->Seeks().size();
  FastSeek(1600);
  EXPECT_EQ(source_->scans,
            (std::vector<MediaTime>{MediaTime::FromMilliseconds(1600)}));
  EXPECT_EQ(Fake()->Seeks().size(), port_seeks);
  EXPECT_TRUE(source_->seeks.empty());
  EXPECT_EQ(machine_->GetState(), S::kSeeking);
  EXPECT_EQ(Pull(), (Names{"seeking"}));
  const auto samples = Fake()->Samples().size();
  Grant(kVideoTrack);
  PortState(PlayerState::kReady);
  PortState(PlayerState::kEndOfStream);
  EXPECT_EQ(Fake()->Samples().size(), samples);
  EXPECT_EQ(machine_->GetReadyState(), ReadyState::kHaveMetadata);
  EXPECT_EQ(machine_->GetState(), S::kSeeking);
  EXPECT_EQ(Pull(), Names{});

  Do([this] {
    source_->scan_resolved(
        {.presentation_time = MediaTime::FromMilliseconds(900),
         .decode_time = MediaTime::FromMilliseconds(900)});
  });
  ASSERT_EQ(Fake()->Seeks().size(), port_seeks + 1);
  EXPECT_EQ(Fake()->Seeks().back(), MediaTime::FromMilliseconds(900));
  EXPECT_EQ(source_->seeks,
            (std::vector<MediaTime>{MediaTime::FromMilliseconds(900)}));
  EXPECT_EQ(source_->seek_ticket, Fake()->Ticket());
  MediaTime current_time;
  Do([this, &current_time] { current_time = machine_->CurrentTime(); });
  EXPECT_EQ(current_time, MediaTime::FromMilliseconds(900));
  Feed(2);
  PortState(PlayerState::kReady);
  EXPECT_EQ(Pull(),
            (Names{"timeupdate", "seeked", "canplay", "canplaythrough"}));
}

TEST_F(MachineTest, AScannedResolutionIsRecordedAsTheFastSeekResolution) {
  const auto recorder = std::make_shared<CollectingRecorder>();
  config_.evidence = recorder;
  Create();
  Load();
  source_->keyframe_interval_ms = 1000;
  source_->scans_for_access_points = true;
  Open();
  Preroll();
  FastSeek(2600);
  EXPECT_TRUE(recorder->Records().empty());
  Do([this] {
    source_->scan_resolved(
        {.presentation_time = MediaTime::FromMilliseconds(2000),
         .decode_time = MediaTime::FromMilliseconds(2000)});
  });
  ASSERT_EQ(recorder->Records().size(), 1U);
  const penumbra::EvidenceRecord fast = recorder->Records()[0];
  EXPECT_EQ(fast.detail,
            static_cast<uint8_t>(penumbra::EvidenceSeekMode::kFast));
  EXPECT_EQ(fast.ticket, Fake()->Ticket());
  EXPECT_EQ(fast.media_time_us, 2'600'000);
  EXPECT_EQ(fast.value, 2'000'000);
}

TEST_F(MachineTest, ASeekThatReplacesAPendingResolutionIgnoresItsAnswer) {
  Create();
  Load();
  source_->keyframe_interval_ms = 1000;
  source_->scans_for_access_points = true;
  Open();
  Preroll();
  FastSeek(1600);
  const auto stale = source_->scan_resolved;
  ASSERT_TRUE(stale);
  Seek(3000);
  ASSERT_EQ(source_->seeks.size(), 1U);
  const size_t port_seeks = Fake()->Seeks().size();
  Do([&stale] {
    stale({.presentation_time = MediaTime::FromMilliseconds(1000),
           .decode_time = MediaTime::FromMilliseconds(1000)});
  });
  EXPECT_EQ(Fake()->Seeks().size(), port_seeks);
  EXPECT_EQ(Fake()->Seeks().back(), MediaTime::FromMilliseconds(3000));
  EXPECT_EQ(source_->seeks.size(), 1U);
}

TEST_F(MachineTest, ReplacingAScanWithABufferedSeekRestartsTheSource) {
  ToBuffered();
  source_->scans_for_access_points = true;
  FastSeek(2000);
  const auto stale = source_->scan_resolved;
  ASSERT_TRUE(stale);
  Seek(300);
  ASSERT_EQ(source_->seeks,
            (std::vector<MediaTime>{MediaTime::FromMilliseconds(300)}));
  const auto ticket = Fake()->Ticket();
  EXPECT_EQ(source_->seek_ticket, ticket);
  Do([&stale] {
    stale({.presentation_time = MediaTime::Zero(),
           .decode_time = MediaTime::Zero()});
  });
  EXPECT_EQ(Fake()->Ticket(), ticket);
  DeliverQueued();
  Grant(kVideoTrack, 2);
  EXPECT_EQ(WrittenMs(kVideoTrack, 0), (std::vector<int64_t>{300, 400}));
}

TEST_F(MachineTest, AnInlineScanCanLandInsideTheRetainedWindow) {
  ToBuffered();
  source_->scans_for_access_points = true;
  source_->inline_scan_result =
      SeekPoint{.presentation_time = MediaTime::FromMilliseconds(500),
                .decode_time = MediaTime::FromMilliseconds(500)};
  FastSeek(1100);
  ASSERT_EQ(source_->scans.size(), 1U);
  ASSERT_EQ(source_->seeks,
            (std::vector<MediaTime>{MediaTime::FromMilliseconds(500)}));
  EXPECT_EQ(Fake()->Seeks().back(), MediaTime::FromMilliseconds(500));
  DeliverAndReady();
  EXPECT_NE(machine_->GetState(), S::kSeeking);
  Grant(kVideoTrack, 2);
  EXPECT_EQ(WrittenMs(kVideoTrack, 0), (std::vector<int64_t>{500, 600}));
}

TEST_F(MachineTest, LoadingAnotherSourceDiscardsAnUnfinishedScan) {
  ToBuffered();
  source_->scans_for_access_points = true;
  FastSeek(2000);
  const auto stale = source_->scan_resolved;
  ASSERT_TRUE(stale);
  Load();
  Open();
  const auto ticket = Fake()->Ticket();
  Do([&stale] {
    stale({.presentation_time = MediaTime::Zero(),
           .decode_time = MediaTime::Zero()});
  });
  EXPECT_EQ(Fake()->Ticket(), ticket);
  Preroll();
  EXPECT_EQ(machine_->GetState(), S::kReady);
}

TEST_F(MachineTest, AFastSeekReplacingAFastSeekUsesOnlyTheLatestAnswer) {
  Create();
  Load(5000);
  source_->keyframe_interval_ms = 1000;
  source_->scans_for_access_points = true;
  Open();
  Preroll();
  FastSeek(1600);
  const auto first = source_->scan_resolved;
  FastSeek(4200);
  ASSERT_EQ(source_->scans.size(), 2U);
  const size_t port_seeks = Fake()->Seeks().size();
  Do([&first] {
    first({.presentation_time = MediaTime::FromMilliseconds(1000),
           .decode_time = MediaTime::FromMilliseconds(1000)});
  });
  EXPECT_EQ(Fake()->Seeks().size(), port_seeks);
  Do([this] {
    source_->scan_resolved(
        {.presentation_time = MediaTime::FromMilliseconds(4000),
         .decode_time = MediaTime::FromMilliseconds(4000)});
  });
  ASSERT_EQ(Fake()->Seeks().size(), port_seeks + 1);
  EXPECT_EQ(Fake()->Seeks().back(), MediaTime::FromMilliseconds(4000));
  EXPECT_EQ(source_->seeks,
            (std::vector<MediaTime>{MediaTime::FromMilliseconds(4000)}));
}

TEST_F(MachineTest, AnAccurateSeekNeverAsksTheSourceToScan) {
  Create();
  Load();
  source_->keyframe_interval_ms = 1000;
  source_->scans_for_access_points = true;
  Open();
  Preroll();
  Seek(1600);
  EXPECT_TRUE(source_->scans.empty());
  EXPECT_EQ(Fake()->Seeks().back(), MediaTime::FromMilliseconds(1600));
}

TEST_F(MachineTest, AFastSeekInsideTheStoreUsesItsKeyFramesInsteadOfScanning) {
  Create();
  Load();
  source_->keyframe_interval_ms = 300;
  source_->mark_access_points = true;
  source_->scans_for_access_points = true;
  source_->Hold();
  Open();
  for (int i = 0; i < 3; ++i) {
    DeliverQueued();
  }
  Feed(3);
  PortState(PlayerState::kReady);
  FastSeek(450);
  EXPECT_TRUE(source_->scans.empty());
  EXPECT_TRUE(source_->seeks.empty());
  EXPECT_EQ(Fake()->Seeks().back(), MediaTime::FromMilliseconds(300));
  Grant(kVideoTrack, 2);
  EXPECT_EQ(WrittenMs(kVideoTrack, 0), (std::vector<int64_t>{300, 400}));
}

TEST_F(MachineTest, ANearestFastSeekInsideTheStoreUsesTheCloserKeyFrame) {
  config_.fast_seek_snap = FastSeekSnap::kNearest;
  Create();
  Load();
  source_->keyframe_interval_ms = 300;
  source_->mark_access_points = true;
  source_->scans_for_access_points = true;
  source_->Hold();
  Open();
  for (int i = 0; i < 3; ++i) {
    DeliverQueued();
  }
  Feed(3);
  PortState(PlayerState::kReady);
  FastSeek(200);
  EXPECT_TRUE(source_->scans.empty());
  EXPECT_EQ(Fake()->Seeks().back(), MediaTime::FromMilliseconds(300));
}

TEST_F(MachineTest, AFastSeekOutsideTheStoreScansEvenWhenSomethingIsBuffered) {
  Create();
  Load();
  source_->keyframe_interval_ms = 300;
  source_->mark_access_points = true;
  source_->scans_for_access_points = true;
  Open();
  Preroll();
  FastSeek(2500);
  EXPECT_EQ(source_->scans,
            (std::vector<MediaTime>{MediaTime::FromMilliseconds(2500)}));
}

TEST_F(MachineTest, AFastSeekFallsBackWhenTheSourceDeclinesToScan) {
  Create();
  Load();
  source_->scans_for_access_points = true;
  source_->decline_scan = true;
  source_->keyframe_interval_ms = 1000;
  Open();
  Preroll();
  FastSeek(1600);
  EXPECT_TRUE(source_->scans.empty());
  EXPECT_EQ(Fake()->Seeks().back(), MediaTime::FromMilliseconds(1000));
}

TEST_F(MachineTest, SeekWhilePlayingWaitsThenPlaysAgain) {
  ToPlaying();
  source_->Hold();
  Seek(2000);
  EXPECT_EQ(Pull(), (Names{"seeking", "timeupdate", "waiting"}));
  EXPECT_EQ(machine_->GetState(), S::kSeeking);
  DeliverAndReady();
  EXPECT_EQ(Pull(), (Names{"timeupdate", "seeked", "canplay", "playing"}));
  EXPECT_EQ(machine_->GetState(), S::kPlaying);
  EXPECT_EQ(Fake()->Rates(), (std::vector<double>{0.0, 1.0, 0.0, 1.0}));
}

TEST_F(MachineTest, SeekClampsToTheSeekableRange) {
  ToReady();
  Seek(10000);
  EXPECT_EQ(Fake()->Seeks().back(), MediaTime::FromSeconds(3));
  Seek(-5);
  EXPECT_EQ(Fake()->Seeks().back(), MediaTime::Zero());
}

TEST_F(MachineTest, SeekFollowsPublishedSeekableRangeChanges) {
  ToReady();
  Do([this] {
    source_->sink->OnSeekableRangeChanged(SeekableRange{
        .start = MediaTime::FromSeconds(5), .end = MediaTime::FromSeconds(8)});
  });
  Do([this] {
    ASSERT_TRUE(machine_->GetSeekableRange().has_value());
    EXPECT_EQ(machine_->GetSeekableRange()->start, MediaTime::FromSeconds(5));
    EXPECT_EQ(machine_->GetSeekableRange()->end, MediaTime::FromSeconds(8));
  });
  Seek(10000);
  EXPECT_EQ(Fake()->Seeks().back(), MediaTime::FromSeconds(8));
  Seek(0);
  EXPECT_EQ(Fake()->Seeks().back(), MediaTime::FromSeconds(5));
}

TEST_F(MachineTest, SeekableRangeChangesBeforeOpenAreIgnored) {
  Create();
  Load();
  Do([this] {
    source_->sink->OnSeekableRangeChanged(SeekableRange{
        .start = MediaTime::FromSeconds(5), .end = MediaTime::FromSeconds(8)});
  });
  Do([this] { EXPECT_FALSE(machine_->GetSeekableRange().has_value()); });
}

TEST_F(MachineTest, ThePlayerIsCreatedWithTheDisplaySettings) {
  Create();
  Do([this] {
    machine_->SetDisplaySettings(
        {.rate_match = penumbra::DisplayRateMatch::kOff});
  });
  Load();
  Open();
  EXPECT_EQ(Fake()->Config().display.rate_match,
            penumbra::DisplayRateMatch::kOff);
  EXPECT_TRUE(Fake()->DisplayUpdates().empty());
}

TEST_F(MachineTest, ThePlayerIsCreatedWithTheCommittedOutputMode) {
  Create();
  Load();
  Open();
  EXPECT_FALSE(Fake()->Config().output_mode.has_value());
}

TEST_F(MachineTest, ARecreatedPlayerKeepsTheCommittedOutputMode) {
  Create();
  Load();
  source_->description.output_mode = penumbra::OutputMode::kPunchOut;
  Open();
  EXPECT_EQ(Fake()->Config().output_mode, penumbra::OutputMode::kPunchOut);
  Do([this] { ReportRecreate(Fake()); });
  EXPECT_EQ(port_.PlayersCreated(), 2);
  EXPECT_EQ(Fake()->Config().output_mode, penumbra::OutputMode::kPunchOut);
}

TEST_F(MachineTest, DisplaySettingChangesReachAnOpenPlayerOnce) {
  ToReady();
  EXPECT_EQ(Fake()->Config().display.rate_match,
            penumbra::DisplayRateMatch::kSeamless);
  Do([this] {
    machine_->SetDisplaySettings(
        {.rate_match = penumbra::DisplayRateMatch::kSeamless});
  });
  EXPECT_TRUE(Fake()->DisplayUpdates().empty());
  Do([this] {
    machine_->SetDisplaySettings(
        {.rate_match = penumbra::DisplayRateMatch::kAlways});
    machine_->SetDisplaySettings(
        {.rate_match = penumbra::DisplayRateMatch::kAlways});
  });
  EXPECT_EQ(Fake()->DisplayUpdates(),
            (std::vector<penumbra::DisplaySettings>{
                {.rate_match = penumbra::DisplayRateMatch::kAlways}}));
}

TEST_F(MachineTest, AStaticPresentationCreatesThePlayerWithItsDuration) {
  ToReady();
  EXPECT_EQ(Fake()->Config().timeline,
            (penumbra::Timeline{.duration = MediaTime::FromSeconds(3),
                                .seekable = std::nullopt}));
  EXPECT_TRUE(Fake()->Timelines().empty());
}

TEST_F(MachineTest, ALivePresentationCreatesThePlayerWithItsSeekableRange) {
  Create();
  Load();
  source_->description.duration = MediaTime::Unknown();
  source_->description.seekable_range = SeekableRange{
      .start = MediaTime::FromSeconds(5), .end = MediaTime::FromSeconds(8)};
  Open();
  EXPECT_EQ(Fake()->Config().timeline,
            (penumbra::Timeline{.duration = MediaTime::Unknown(),
                                .seekable = penumbra::TimeRange{
                                    .start = MediaTime::FromSeconds(5),
                                    .end = MediaTime::FromSeconds(8)}}));
}

TEST_F(MachineTest, TimelineChangesReachThePlayerOnceAndInOrder) {
  ToReady();
  const SeekableRange range{.start = MediaTime::FromSeconds(5),
                            .end = MediaTime::FromSeconds(8)};
  Do([this] { source_->sink->OnDurationChanged(MediaTime::FromSeconds(3)); });
  EXPECT_TRUE(Fake()->Timelines().empty());
  Do([this] { source_->sink->OnDurationChanged(MediaTime::FromSeconds(9)); });
  Do([this] { source_->sink->OnDurationChanged(MediaTime::FromSeconds(9)); });
  Do([this, range] { source_->sink->OnSeekableRangeChanged(range); });
  Do([this, range] { source_->sink->OnSeekableRangeChanged(range); });
  Do([this] { source_->sink->OnSeekableRangeChanged(std::nullopt); });
  Do([this] { source_->sink->OnSeekableRangeChanged(std::nullopt); });
  const penumbra::TimeRange port_range{.start = MediaTime::FromSeconds(5),
                                       .end = MediaTime::FromSeconds(8)};
  EXPECT_EQ(Fake()->Timelines(),
            (std::vector<penumbra::Timeline>{
                {.duration = MediaTime::FromSeconds(9), .seekable = {}},
                {.duration = MediaTime::FromSeconds(9), .seekable = port_range},
                {.duration = MediaTime::FromSeconds(9), .seekable = {}}}));
}

TEST_F(MachineTest, ARecreatedPlayerCarriesTheLatestTimeline) {
  ToPlaying();
  Do([this] { source_->sink->OnDurationChanged(MediaTime::FromSeconds(9)); });
  Do([this] {
    source_->sink->OnSeekableRangeChanged(SeekableRange{
        .start = MediaTime::FromSeconds(1), .end = MediaTime::FromSeconds(2)});
  });
  Do([this] { ReportRecreate(Fake()); });
  EXPECT_EQ(port_.PlayersCreated(), 2);
  EXPECT_EQ(Fake()->Config().timeline,
            (penumbra::Timeline{.duration = MediaTime::FromSeconds(9),
                                .seekable = penumbra::TimeRange{
                                    .start = MediaTime::FromSeconds(1),
                                    .end = MediaTime::FromSeconds(2)}}));
  EXPECT_TRUE(Fake()->Timelines().empty());
}

TEST_F(MachineTest, AFailedTimelineUpdateLeavesPlaybackRunning) {
  ToPlaying();
  Fake()->FailNextTimeline(absl::UnavailableError("media source closed"));
  Do([this] { source_->sink->OnDurationChanged(MediaTime::FromSeconds(9)); });
  EXPECT_EQ(Fake()->Timelines().size(), 1U);
  EXPECT_FALSE(machine_->GetError().has_value());
  EXPECT_EQ(machine_->GetState(), S::kPlaying);
  EXPECT_EQ(port_.PlayersCreated(), 1);
  EXPECT_EQ(machine_->GetDuration(), MediaTime::FromSeconds(9));
}

TEST_F(MachineTest, SeekRejectsNonFinitePositions) {
  ToReady();
  Do([this] {
    EXPECT_EQ(machine_->Seek(MediaTime::Unknown()).code(),
              absl::StatusCode::kInvalidArgument);
    EXPECT_EQ(machine_->Seek(MediaTime::Infinite()).code(),
              absl::StatusCode::kInvalidArgument);
  });
  EXPECT_TRUE(Fake()->Seeks().empty());
}

TEST_F(MachineTest, SeekBeforeMetadataBecomesTheDefaultStartPosition) {
  Create();
  Load();
  Seek(300);
  EXPECT_EQ(Pull(), (Names{"loadstart"}));
  Open();
  EXPECT_EQ(Pull(),
            (Names{"durationchange", "resize", "loadedmetadata", "seeking"}));
  EXPECT_EQ(Fake()->Seeks(),
            (std::vector<MediaTime>{MediaTime::FromMilliseconds(300)}));
  Do([this] {
    EXPECT_EQ(machine_->CurrentTime(), MediaTime::FromMilliseconds(300));
  });
}

TEST_F(MachineTest, SecondSeekAbortsTheFirst) {
  ToReady();
  source_->Hold();
  Seek(2000);
  Seek(2200);
  EXPECT_EQ(Pull(), (Names{"seeking"}));
  DeliverAndReady();
  EXPECT_EQ(Pull(), (Names{"timeupdate", "seeked", "canplay"}));
  EXPECT_EQ(Fake()->Ticket(), 3);
}

TEST_F(MachineTest, SeekStormCoalescesToTheLatestTarget) {
  ToReady();
  source_->Hold();
  for (int64_t target = 100; target <= 10000; target += 100) {
    Seek(target);
  }
  EXPECT_EQ(Pull(), (Names{"seeking"}));
  EXPECT_EQ(Fake()->Seeks().back(), MediaTime::FromMilliseconds(3000));
  EXPECT_EQ(Fake()->Ticket(), 101U);
  EXPECT_TRUE(machine_->IsSeeking());
  MediaTime current_time;
  Do([this, &current_time] { current_time = machine_->CurrentTime(); });
  EXPECT_EQ(current_time, MediaTime::FromSeconds(3));
  DeliverAndReady();
  Feed(1);
  EXPECT_EQ(Pull(),
            (Names{"progress", "suspend", "timeupdate", "seeked", "canplay",
                   "canplaythrough", "timeupdate", "ended"}));
  EXPECT_FALSE(machine_->IsSeeking());
  EXPECT_TRUE(machine_->IsEnded());
}

TEST_F(MachineTest, SeekDuringPrerollReturnsToPrerolling) {
  Create();
  Load();
  Open();
  source_->Hold();
  Seek(2000);
  EXPECT_EQ(machine_->GetState(), S::kSeeking);
  DeliverBatch(kVideoTrack, 1);
  DeliverBatch(kAudioTrack, 1);
  PortState(PlayerState::kReady);
  EXPECT_EQ(machine_->GetState(), S::kPrerolling);
  EXPECT_EQ(machine_->GetReadyState(), ReadyState::kHaveCurrentData);
  EXPECT_EQ(Pull(),
            (Names{"loadstart", "durationchange", "resize", "loadedmetadata",
                   "seeking", "loadeddata", "timeupdate", "seeked"}));
}

TEST_F(MachineTest, SeekCompletingWithoutFutureDataBuffers) {
  ToReady();
  source_->Hold();
  Seek(500);
  DeliverBatch(kVideoTrack, 1);
  DeliverBatch(kAudioTrack, 1);
  PortState(PlayerState::kReady);
  EXPECT_EQ(machine_->GetState(), S::kBuffering);
  EXPECT_EQ(machine_->GetReadyState(), ReadyState::kHaveCurrentData);
}

TEST_F(MachineTest, StaleSamplesAfterASeekAreDropped) {
  ToReady();
  source_->Hold();
  Grant(kVideoTrack);
  Seek(500);
  Do([this] { source_->Release(); });
  EXPECT_TRUE(Fake()->Samples().empty());
  EXPECT_EQ(machine_->GetReadyState(), ReadyState::kHaveMetadata);
}

TEST_F(MachineTest, ASourceThatStatesNoConfigurationAfterASeekFailsOnce) {
  ToReady();
  Pull();
  source_->Hold();
  Seek(2000);
  Grant(kVideoTrack);
  Grant(kAudioTrack);
  EXPECT_FALSE(machine_->GetError().has_value());
  source_->omit_configuration = true;
  DeliverQueued();
  ASSERT_TRUE(machine_->GetError().has_value());
  EXPECT_EQ(machine_->GetError()->detail.code,
            base::ErrorCode::kPlayerInternal);
  EXPECT_EQ(machine_->GetError()->detail.context.at("source_error"),
            "sample states no configuration");
  EXPECT_FALSE(machine_->GetError()->detail.context.at("track").empty());
  EXPECT_EQ(machine_->GetState(), S::kError);
  EXPECT_EQ(port_.ActivePlayers(), 0);
  const Names events = Pull();
  EXPECT_EQ(std::ranges::count(events, "error"), 1);
}

TEST_F(MachineTest, ReachingTheEndWhilePlayingPausesThenEnds) {
  ToEnded();
  Pull();
  EXPECT_EQ(machine_->GetState(), S::kEnded);
  EXPECT_TRUE(machine_->IsEnded());
  EXPECT_TRUE(machine_->IsPaused());
  EXPECT_EQ(machine_->GetNetworkState(), NetworkState::kIdle);
  EXPECT_EQ(Fake()->Rates().back(), 0.0);
}

TEST_F(MachineTest, EndOfPlaybackEventOrder) {
  Create();
  Load(600);
  Open();
  Preroll();
  StartPlayback();
  Pull();
  Feed(1);
  EXPECT_EQ(Pull(),
            (Names{"progress", "suspend", "timeupdate", "pause", "ended"}));
  EXPECT_TRUE(PulledEvent("ended").state.ended);
  EXPECT_EQ(PulledEvent("ended").state.current_time,
            MediaTime::FromMilliseconds(600));
  EXPECT_EQ(PulledEvent("suspend").state.network, NetworkState::kIdle);
}

TEST_F(MachineTest, EndWhilePausedOmitsPause) {
  Create();
  PreloadAuto();
  Load(600);
  Open();
  Preroll();
  Pull();
  Feed(1);
  EXPECT_EQ(Pull(), (Names{"timeupdate", "ended"}));
  EXPECT_EQ(machine_->GetState(), S::kEnded);
}

TEST_F(MachineTest, EndedSnapshotsReflectLoopWhenTheEventWasQueued) {
  ToEnded();
  Do([this] {
    machine_->SetLoop(true);
    EXPECT_TRUE(machine_->SetMuted(true).ok());
    machine_->SetLoop(false);
    EXPECT_TRUE(machine_->IsEnded());
  });
  Pull();
  EXPECT_TRUE(PulledEvent("ended").state.ended);
  EXPECT_FALSE(PulledEvent("volumechange").state.ended);
}

TEST_F(MachineTest, LoopSetAtTheEndClearsEndedAndNothingElse) {
  ToEnded();
  Pull();
  const size_t rate_changes = Fake()->Rates().size();
  MediaTime current_time;
  Do([this, &current_time] {
    machine_->SetLoop(true);
    current_time = machine_->CurrentTime();
  });
  EXPECT_FALSE(machine_->IsEnded());
  EXPECT_TRUE(machine_->IsPaused());
  EXPECT_FALSE(machine_->IsSeeking());
  EXPECT_EQ(machine_->GetState(), S::kEnded);
  EXPECT_EQ(current_time, MediaTime::FromMilliseconds(600));
  EXPECT_EQ(Fake()->Rates().size(), rate_changes);
  EXPECT_TRUE(Fake()->Seeks().empty());
  EXPECT_TRUE(Pull().empty());
}

TEST_F(MachineTest, ClearingLoopAtTheEndRestoresEnded) {
  ToEnded();
  Pull();
  Do([this] { machine_->SetLoop(true); });
  EXPECT_FALSE(machine_->IsEnded());
  Do([this] { machine_->SetLoop(false); });
  EXPECT_TRUE(machine_->IsEnded());
  EXPECT_TRUE(machine_->IsPaused());
  EXPECT_EQ(machine_->GetState(), S::kEnded);
  EXPECT_TRUE(Pull().empty());
}

TEST_F(MachineTest, PlayWithLoopSetAtTheEndSeeksToTheStart) {
  ToEnded();
  Pull();
  Do([this] { machine_->SetLoop(true); });
  StartPlayback();
  EXPECT_EQ(Pull(), (Names{"seeking", "play", "waiting"}));
  EXPECT_FALSE(PulledEvent("seeking").state.ended);
  EXPECT_EQ(PulledEvent("seeking").state.current_time, MediaTime::Zero());
  EXPECT_FALSE(machine_->IsEnded());
  EXPECT_FALSE(machine_->IsPaused());
  EXPECT_EQ(machine_->GetState(), S::kSeeking);
  EXPECT_EQ(Fake()->Seeks().back(), MediaTime::Zero());
  Do([this] { machine_->SetLoop(false); });
  EXPECT_FALSE(machine_->IsEnded());
}

TEST_F(MachineTest, PlayAfterEndSeeksToTheStart) {
  ToEnded();
  Pull();
  StartPlayback();
  EXPECT_EQ(Pull(), (Names{"seeking", "play", "waiting"}));
  EXPECT_FALSE(machine_->IsEnded());
  EXPECT_FALSE(machine_->IsPaused());
  EXPECT_EQ(machine_->GetState(), S::kSeeking);
  EXPECT_EQ(Fake()->Seeks().back(), MediaTime::Zero());
}

TEST_F(MachineTest, PlayAfterEndEndsAgainWhenThePortDrainsBeforeReady) {
  Create();
  PreloadAuto();
  Load(600);
  Open();
  Preroll();
  Feed(1);
  ASSERT_TRUE(machine_->IsEnded());
  Pull();
  StartPlayback();
  ASSERT_EQ(machine_->GetState(), S::kSeeking);
  Pull();
  Feed(3);
  EXPECT_EQ(Pull(),
            (Names{"timeupdate", "seeked", "canplay", "playing", "play:ok",
                   "canplaythrough", "timeupdate", "pause", "ended"}));
  EXPECT_TRUE(machine_->IsEnded());
  EXPECT_TRUE(machine_->IsPaused());
  EXPECT_EQ(machine_->GetState(), S::kEnded);
  EXPECT_EQ(Fake()->Rates().back(), 0.0);
}

TEST_F(MachineTest, SeekCompletesAndEndsWhenThePortDrainsBeforeReady) {
  Create();
  Load(600);
  Open();
  Preroll();
  Pull();
  Seek(300);
  ASSERT_EQ(machine_->GetState(), S::kSeeking);
  Feed(2);
  EXPECT_EQ(Pull(),
            (Names{"seeking", "progress", "suspend", "timeupdate", "seeked",
                   "canplay", "canplaythrough", "timeupdate", "ended"}));
  EXPECT_TRUE(machine_->IsEnded());
  EXPECT_EQ(machine_->GetState(), S::kEnded);
}

TEST_F(MachineTest, LoopRestartsInsteadOfEnding) {
  Create();
  PreloadAuto();
  Do([this] { machine_->SetLoop(true); });
  Load(600);
  Open();
  Preroll();
  StartPlayback();
  Pull();
  Feed(1);
  EXPECT_EQ(Pull(), (Names{"seeking", "timeupdate", "waiting"}));
  EXPECT_FALSE(machine_->IsEnded());
  EXPECT_FALSE(machine_->IsPaused());
  EXPECT_EQ(machine_->GetState(), S::kSeeking);
  EXPECT_EQ(Fake()->Seeks().back(), MediaTime::Zero());
}

TEST_F(MachineTest, SeekBackwardInsideTheBackBufferNeedsNoSourceSeek) {
  ToBuffered();
  SetMediaTime(700);
  const size_t requests = source_->requests.size();
  const int64_t video_cursor = source_->cursor_ms[kVideoTrack];
  Seek(200);
  EXPECT_EQ(Pull(), (Names{"seeking"}));
  EXPECT_TRUE(source_->seeks.empty());
  EXPECT_EQ(source_->requests.size(), requests);
  EXPECT_EQ(source_->cursor_ms[kVideoTrack], video_cursor);
  EXPECT_EQ(Fake()->Seeks(),
            (std::vector<MediaTime>{MediaTime::FromMilliseconds(200)}));
  EXPECT_EQ(Fake()->Ticket(), 2);
  EXPECT_EQ(source_->seek_ticket, 1);
  EXPECT_EQ(machine_->GetReadyState(), ReadyState::kHaveMetadata);
  Grant(kVideoTrack, 3);
  Grant(kAudioTrack, 2);
  EXPECT_EQ(WrittenMs(kVideoTrack, 0), (std::vector<int64_t>{200, 300, 400}));
  EXPECT_EQ(WrittenMs(kAudioTrack, 0), (std::vector<int64_t>{200, 300}));
}

TEST_F(MachineTest, SeekForwardInsideTheForwardBufferNeedsNoSourceSeek) {
  ToBuffered();
  SetMediaTime(100);
  Seek(400);
  EXPECT_TRUE(source_->seeks.empty());
  EXPECT_EQ(Fake()->Seeks(),
            (std::vector<MediaTime>{MediaTime::FromMilliseconds(400)}));
  Grant(kVideoTrack, 5);
  EXPECT_EQ(WrittenMs(kVideoTrack, 0), (std::vector<int64_t>{400, 500}));
}

TEST_F(MachineTest, ARewoundSeekRestartsAtTheKeyframeOfEveryTrack) {
  Create();
  Load();
  source_->Hold();
  Open();
  Inject(kVideoTrack, 0, "K..");
  Inject(kAudioTrack, 0, "KKK");
  Grant(kVideoTrack, 3);
  Grant(kAudioTrack, 3);
  PortState(PlayerState::kReady);
  Seek(250);
  EXPECT_TRUE(source_->seeks.empty());
  Grant(kVideoTrack, 3);
  Grant(kAudioTrack, 3);
  EXPECT_EQ(WrittenMs(kVideoTrack, 0), (std::vector<int64_t>{0, 100, 200}));
  EXPECT_EQ(WrittenMs(kAudioTrack, 0), (std::vector<int64_t>{200}));
}

TEST_F(MachineTest, ABatchRequestedBeforeARewoundSeekIsAppendedAfterIt) {
  ToBuffered(1);
  ASSERT_FALSE(source_->queued.empty());
  Seek(100);
  EXPECT_TRUE(source_->seeks.empty());
  DeliverQueued();
  EXPECT_FALSE(machine_->GetError().has_value());
  Grant(kVideoTrack, 8);
  EXPECT_EQ(WrittenMs(kVideoTrack, 0),
            (std::vector<int64_t>{100, 200, 300, 400, 500}));
}

TEST_F(MachineTest, ARewoundSeekCompletesFromTheStoreWithoutAFetch) {
  ToBuffered();
  source_->queued.clear();
  Seek(100);
  EXPECT_EQ(Pull(), (Names{"seeking"}));
  EXPECT_TRUE(machine_->IsSeeking());
  EXPECT_EQ(machine_->GetReadyState(), ReadyState::kHaveMetadata);
  PortState(PlayerState::kReady);
  EXPECT_EQ(Pull(),
            (Names{"timeupdate", "seeked", "canplay", "canplaythrough"}));
  EXPECT_FALSE(machine_->IsSeeking());
  EXPECT_EQ(machine_->GetReadyState(), ReadyState::kHaveEnoughData);
  EXPECT_TRUE(source_->seeks.empty());
}

TEST_F(MachineTest, ABufferedSeekRecordsRenditionsUnderTheNewTicket) {
  const auto recorder = std::make_shared<CollectingRecorder>();
  config_.evidence = recorder;
  const auto low = std::make_shared<const SampleRendition>(SampleRendition{
      .id = "low", .index = 0, .bitrate = 200'000, .period = 0});
  const auto high = std::make_shared<const SampleRendition>(SampleRendition{
      .id = "high", .index = 1, .bitrate = 800'000, .period = 0});
  const auto audio = std::make_shared<const SampleRendition>(SampleRendition{
      .id = "audio", .index = 0, .bitrate = 64'000, .period = 0});
  Create();
  PreloadAuto();
  Load();
  source_->Hold();
  Open();
  Inject(kVideoTrack, 0, "KKK", low);
  Inject(kAudioTrack, 0, "KKK", audio);
  Inject(kVideoTrack, 300, "KKK", high);
  Inject(kAudioTrack, 300, "KKK", audio);
  Feed(2);
  PortState(PlayerState::kReady);
  SetMediaTime(500);
  ASSERT_EQ(WrittenMs(kVideoTrack, 0),
            (std::vector<int64_t>{0, 100, 200, 300, 400, 500}));

  const size_t requests = source_->requests.size();
  const size_t evidence_before_seek = recorder->Records().size();
  const penumbra::SeekTicket source_ticket = source_->seek_ticket;
  Seek(100);
  const penumbra::SeekTicket presentation_ticket = Fake()->Ticket();
  ASSERT_NE(presentation_ticket, source_ticket);
  EXPECT_EQ(source_->seek_ticket, source_ticket);
  EXPECT_TRUE(source_->seeks.empty());
  EXPECT_EQ(source_->requests.size(), requests);

  Inject(kVideoTrack, 600, "KKK", low);
  Grant(kVideoTrack, 8);
  Grant(kAudioTrack, 5);
  EXPECT_EQ(WrittenMs(kVideoTrack, 0),
            (std::vector<int64_t>{100, 200, 300, 400, 500, 600, 700, 800}));
  EXPECT_EQ(WrittenMs(kAudioTrack, 0),
            (std::vector<int64_t>{100, 200, 300, 400, 500}));
  EXPECT_FALSE(machine_->GetError().has_value());
  EXPECT_TRUE(source_->seeks.empty());

  std::vector<penumbra::EvidenceRecord> renditions;
  for (size_t i = evidence_before_seek; i < recorder->Records().size(); ++i) {
    const auto& record = recorder->Records()[i];
    if (record.kind == penumbra::EvidenceKind::kRendition) {
      EXPECT_EQ(record.ticket, presentation_ticket);
      renditions.push_back(record);
    }
  }
  ASSERT_EQ(renditions.size(), 4U);
  const auto expect_rendition = [&renditions](
                                    size_t i, uint32_t track, int64_t pts_us,
                                    const SampleRendition& rendition) {
    SCOPED_TRACE(i);
    EXPECT_EQ(renditions[i].track_id, track);
    EXPECT_EQ(renditions[i].media_time_us, pts_us);
    EXPECT_EQ(renditions[i].count, rendition.index);
    EXPECT_EQ(renditions[i].value, rendition.bitrate);
  };
  expect_rendition(0, kVideoTrack, 100'000, *low);
  expect_rendition(1, kVideoTrack, 300'000, *high);
  expect_rendition(2, kVideoTrack, 600'000, *low);
  expect_rendition(3, kAudioTrack, 100'000, *audio);
}

TEST_F(MachineTest, ThePictureChangesWhenPresentationReachesTheNewPeriod) {
  Create();
  Load();
  source_->Hold();
  Open();
  const auto first = std::make_shared<const SampleRendition>(SampleRendition{
      .id = "wide", .index = 0, .bitrate = 800'000, .period = 0});
  const auto second = std::make_shared<const SampleRendition>(SampleRendition{
      .id = "tall", .index = 0, .bitrate = 800'000, .period = 1});
  penumbra::StreamInfo tall_info = VideoStream().info;
  auto& tall = std::get<penumbra::VideoInfo>(tall_info.format);
  tall.display_width = 360;
  tall.display_height = 640;
  const auto tall_configuration =
      std::make_shared<const penumbra::StreamInfo>(tall_info);
  Inject(kVideoTrack, 0, "KKK", first);
  Inject(kAudioTrack, 0, "KKK", nullptr);
  Inject(kVideoTrack, 300, "KKK", second, tall_configuration);
  Inject(kAudioTrack, 300, "KKK", nullptr);
  Feed(2);
  PortState(PlayerState::kReady);
  Pull();

  const auto picture = [this] {
    std::optional<pipeline::PictureInfo> current;
    Do([this, &current] { current = machine_->Picture(); });
    return current;
  };
  SetMediaTime(200);
  EXPECT_EQ(picture(),
            (pipeline::PictureInfo{
                .display_width = 640, .display_height = 360, .period = 0}));
  EXPECT_EQ(std::ranges::count(Pull(), "resize"), 0);
  SetMediaTime(300);
  EXPECT_EQ(picture(),
            (pipeline::PictureInfo{
                .display_width = 360, .display_height = 640, .period = 1}));
  EXPECT_EQ(std::ranges::count(Pull(), "resize"), 1);
  SetMediaTime(500);
  static_cast<void>(picture());
  EXPECT_EQ(std::ranges::count(Pull(), "resize"), 0);
}

TEST_F(MachineTest, ABufferedSeekRestoresThePictureOfTheReadAheadSamples) {
  Create();
  Load();
  source_->Hold();
  Open();
  penumbra::StreamInfo tall_info = VideoStream().info;
  auto& tall = std::get<penumbra::VideoInfo>(tall_info.format);
  tall.display_width = 360;
  tall.display_height = 640;
  Inject(kVideoTrack, 0, "KKK", nullptr);
  Inject(kAudioTrack, 0, "KKK", nullptr);
  Inject(kVideoTrack, 300, "KKK", nullptr,
         std::make_shared<const penumbra::StreamInfo>(tall_info));
  Inject(kAudioTrack, 300, "KKK", nullptr);
  Feed(2);
  PortState(PlayerState::kReady);
  Pull();

  Seek(400);
  EXPECT_TRUE(source_->seeks.empty());
  std::optional<pipeline::PictureInfo> current;
  Do([this, &current] { current = machine_->Picture(); });
  EXPECT_EQ(current,
            (pipeline::PictureInfo{
                .display_width = 360, .display_height = 640, .period = 0}));

  Seek(100);
  EXPECT_TRUE(source_->seeks.empty());
  Do([this, &current] { current = machine_->Picture(); });
  EXPECT_EQ(current,
            (pipeline::PictureInfo{
                .display_width = 640, .display_height = 360, .period = 0}));
}

TEST_F(MachineTest, ASeekOutsideTheStoredRangeSeeksTheSourceWithOneTicket) {
  ToBuffered();
  Seek(2000);
  EXPECT_EQ(source_->seeks,
            (std::vector<MediaTime>{MediaTime::FromMilliseconds(2000)}));
  EXPECT_EQ(source_->seek_ticket, Fake()->Ticket());
  Seek(0);
  EXPECT_EQ(source_->seeks.size(), 2U);
  EXPECT_EQ(source_->seek_ticket, Fake()->Ticket());
  EXPECT_EQ(source_->requests.back().ticket, Fake()->Ticket());
}

TEST_F(MachineTest, ASeekWhereATrackHasNoRestartKeyframeSeeksTheSource) {
  Create();
  Load();
  source_->Hold();
  Open();
  Inject(kVideoTrack, 0, "...");
  Inject(kAudioTrack, 0, "KKK");
  Seek(150);
  EXPECT_EQ(source_->seeks,
            (std::vector<MediaTime>{MediaTime::FromMilliseconds(150)}));
  EXPECT_EQ(source_->seek_ticket, Fake()->Ticket());
}

TEST_F(MachineTest, FastSeekInsideTheStoreRestartsAtTheSnappedKeyframe) {
  Create();
  Load();
  source_->keyframe_interval_ms = 300;
  source_->Hold();
  Open();
  for (int i = 0; i < 3; ++i) {
    DeliverQueued();
  }
  Feed(3);
  PortState(PlayerState::kReady);
  FastSeek(450);
  EXPECT_TRUE(source_->seeks.empty());
  EXPECT_EQ(Fake()->Seeks().back(), MediaTime::FromMilliseconds(300));
  Grant(kVideoTrack, 2);
  EXPECT_EQ(WrittenMs(kVideoTrack, 0), (std::vector<int64_t>{300, 400}));
}

TEST_F(MachineTest, ARewoundSeekIntoAnEndedStoreSendsEndOfStreamAgain) {
  Create();
  PreloadAuto();
  Load(600);
  Open();
  Preroll();
  Feed(1);
  ASSERT_TRUE(machine_->IsEnded());
  Pull();
  Seek(300);
  EXPECT_TRUE(source_->seeks.empty());
  Grant(kVideoTrack, 8);
  Grant(kAudioTrack, 8);
  Grant(kVideoTrack, 1);
  Grant(kAudioTrack, 1);
  PortState(PlayerState::kReady);
  EXPECT_FALSE(machine_->GetError().has_value());
  EXPECT_EQ(WrittenMs(kVideoTrack, 0), (std::vector<int64_t>{300, 400, 500}));
}

TEST_F(MachineTest, TheSourceKeepsItsTicketAcrossARewoundSeek) {
  ToBuffered();
  const auto sink = source_->sink;
  const auto source_ticket = source_->seek_ticket;
  Seek(100);
  PortState(PlayerState::kReady);
  Do([&] {
    Fake()->SetMediaTime(MediaTime::FromMilliseconds(100));
    EXPECT_EQ(sink->PlaybackPosition(source_ticket),
              MediaTime::FromMilliseconds(100));
    EXPECT_FALSE(sink->PlaybackPosition(Fake()->Ticket()).has_value());
    EXPECT_EQ(sink->PlaybackRate(source_ticket), 0.0);
    EXPECT_FALSE(sink->PlaybackRate(Fake()->Ticket()).has_value());
  });
}

TEST_F(MachineTest, ARecreatedPlayerResumesFromTheStore) {
  ToBuffered();
  SetMediaTime(400);
  Do([this] { ReportRecreate(Fake()); });
  EXPECT_EQ(port_.PlayersCreated(), 2);
  EXPECT_TRUE(source_->seeks.empty());
  for (const auto& request : source_->requests) {
    EXPECT_EQ(request.ticket, 1);
  }
  EXPECT_EQ(Fake()->Seeks(),
            (std::vector<MediaTime>{MediaTime::FromMilliseconds(400)}));
  Grant(kVideoTrack, 3);
  Grant(kAudioTrack, 3);
  EXPECT_EQ(WrittenMs(kVideoTrack, 0), (std::vector<int64_t>{400, 500}));
  EXPECT_EQ(WrittenMs(kAudioTrack, 0), (std::vector<int64_t>{400, 500}));
  PortState(PlayerState::kReady);
  EXPECT_FALSE(machine_->GetError().has_value());
}

TEST_F(MachineTest, ARecreatedPlayerIsToldTheConfigurationInEffect) {
  Create();
  Load();
  penumbra::StreamInfo switched = VideoStream().info;
  std::get<penumbra::VideoInfo>(switched.format).coded_width = 1280;
  source_->pending_configuration[kVideoTrack] =
      std::make_shared<const penumbra::StreamInfo>(switched);
  source_->Hold();
  Open();
  for (size_t i = 0; i < 3; ++i) {
    DeliverQueued();
  }
  Feed(3);
  PortState(PlayerState::kReady);
  Pull();
  ASSERT_FALSE(Fake()->Samples().empty());
  size_t announced = 0;
  for (const penumbra::EncodedSample& sample : Fake()->Samples()) {
    announced += sample.config_change != nullptr ? 1 : 0;
  }
  EXPECT_EQ(announced, 1U);
  SetMediaTime(400);
  Do([this] { ReportRecreate(Fake()); });
  ASSERT_EQ(port_.PlayersCreated(), 2);
  EXPECT_TRUE(source_->seeks.empty());
  Grant(kVideoTrack, 3);
  Grant(kAudioTrack, 3);
  std::vector<int32_t> widths;
  for (const penumbra::EncodedSample& sample : Fake()->Samples()) {
    if (sample.track_id == kAudioTrack) {
      EXPECT_EQ(sample.config_change, nullptr);
      continue;
    }
    widths.push_back(
        sample.config_change == nullptr
            ? 0
            : std::get<penumbra::VideoInfo>(sample.config_change->format)
                  .coded_width);
  }
  EXPECT_EQ(widths, (std::vector<int32_t>{1280, 0}));
  EXPECT_FALSE(machine_->GetError().has_value());
}

TEST_F(MachineTest, AnInterstitialReachesThePortAsOneContinuousTimeline) {
  Create();
  source_ = std::make_shared<test::SourceControl>();
  source_->description.streams = {VideoStream(), AudioStream()};
  source_->description.duration = MediaTime::FromMilliseconds(2000);
  auto asset = std::make_shared<test::SourceControl>();
  penumbra::StreamConfig asset_video = VideoStream();
  asset_video.info.track_id = 91;
  std::get<penumbra::VideoInfo>(asset_video.info.format).coded_width = 1280;
  penumbra::StreamConfig asset_audio = AudioStream();
  asset_audio.info.track_id = 92;
  asset->description.streams = {asset_video, asset_audio};
  asset->description.duration = MediaTime::FromMilliseconds(300);
  Do([this, asset] {
    machine_->Load([this, asset]() -> std::unique_ptr<SampleSource> {
      SpliceOptions options;
      options.batch_samples = 4;
      options.asset_source =
          [asset](const std::string&) -> std::unique_ptr<SampleSource> {
        return std::make_unique<test::FakeSampleSource>(asset);
      };
      auto spliced = std::make_unique<InterstitialSplicer>(
          std::make_unique<test::FakeSampleSource>(source_),
          std::move(options));
      EXPECT_TRUE(
          spliced
              ->Expect({.id = "break",
                        .start = MediaTime::FromMilliseconds(400),
                        .resume_offset = penumbra::TimeDelta::Zero(),
                        .playout_limit = penumbra::TimeDelta::Unknown()})
              .ok());
      EXPECT_TRUE(
          spliced
              ->Resolve("break",
                        {{.uri = "ad",
                          .declared_duration =
                              penumbra::TimeDelta::FromMilliseconds(300)}})
              .ok());
      return spliced;
    });
  });
  source_->Hold();
  Open();
  Do([asset] {
    if (asset->opened) {
      asset->CompleteOpen();
    }
  });
  for (int round = 0; round < 12; ++round) {
    DeliverQueued();
    TryGrant(kVideoTrack, 3);
    TryGrant(kAudioTrack, 3);
    PortState(PlayerState::kReady);
    SetMediaTime(static_cast<int64_t>(round) * 100);
  }
  EXPECT_FALSE(machine_->GetError().has_value());
  const std::vector<int64_t> video = WrittenMs(kVideoTrack, 0);
  ASSERT_GE(video.size(), 9U);
  for (size_t index = 1; index < video.size(); ++index) {
    EXPECT_EQ(video[index], video[index - 1] + 100) << index;
  }
  std::vector<int32_t> widths;
  for (const penumbra::EncodedSample& sample : Fake()->Samples()) {
    if (sample.track_id == kVideoTrack && sample.config_change != nullptr) {
      widths.push_back(
          std::get<penumbra::VideoInfo>(sample.config_change->format)
              .coded_width);
    }
  }
  EXPECT_EQ(widths, (std::vector<int32_t>{1280, 640}));
  EXPECT_EQ(machine_->GetDuration(), MediaTime::FromMilliseconds(2300));
}

TEST_F(MachineTest, ARecreatedPlayerOutsideTheStoreSeeksTheSource) {
  ToBuffered();
  SetMediaTime(2000);
  Do([this] { ReportRecreate(Fake()); });
  EXPECT_EQ(source_->seeks,
            (std::vector<MediaTime>{MediaTime::FromMilliseconds(2000)}));
}

TEST_F(MachineTest, StalledSourceBuffersAndRecoversAutomatically) {
  ToPlaying();
  Stall();
  EXPECT_EQ(Pull(), (Names{"timeupdate", "waiting"}));
  EXPECT_EQ(machine_->GetState(), S::kBuffering);
  EXPECT_EQ(machine_->GetReadyState(), ReadyState::kHaveCurrentData);
  EXPECT_FALSE(machine_->IsPaused());
  EXPECT_EQ(Fake()->Rates(), (std::vector<double>{0.0, 1.0, 0.0}));
  Do([this] { source_->Release(); });
  EXPECT_TRUE(Pull().empty());
  PortState(PlayerState::kReady);
  EXPECT_EQ(Pull(), (Names{"canplay", "playing", "canplaythrough"}));
  EXPECT_EQ(machine_->GetState(), S::kPlaying);
  EXPECT_EQ(Fake()->Rates(), (std::vector<double>{0.0, 1.0, 0.0, 1.0}));
}

TEST_F(MachineTest, PausingWhileBufferingSettlesInPaused) {
  ToBuffering();
  Pull();
  Pause();
  EXPECT_EQ(Pull(), (Names{"timeupdate", "pause"}));
  EXPECT_EQ(machine_->GetState(), S::kBuffering);
  Do([this] { source_->Release(); });
  PortState(PlayerState::kReady);
  EXPECT_EQ(machine_->GetState(), S::kPaused);
  EXPECT_EQ(Fake()->Rates().back(), 0.0);
}

TEST_F(MachineTest, SeekWhileBufferingAbandonsTheStall) {
  ToBuffering();
  Pull();
  Seek(100);
  EXPECT_EQ(machine_->GetState(), S::kSeeking);
  EXPECT_EQ(Pull(), (Names{"seeking"}));
}

TEST_F(MachineTest, EndWhileBufferingEnds) {
  ToBuffering();
  Pull();
  PortState(PlayerState::kEndOfStream);
  EXPECT_EQ(machine_->GetState(), S::kEnded);
  EXPECT_EQ(Pull(), (Names{"timeupdate", "pause", "ended"}));
}

TEST_F(MachineTest, ReadyReportedByOurOwnPauseIsNotAnUnderflow) {
  ToPlaying();
  Pause();
  StartPlayback();
  PortState(PlayerState::kReady);
  PortState(PlayerState::kPresenting);
  EXPECT_EQ(Pull(),
            (Names{"timeupdate", "pause", "play", "playing", "play:ok"}));
  EXPECT_EQ(machine_->GetState(), S::kPlaying);
}

TEST_F(MachineTest, LateEventsFromOurOwnRateCommandsAreNotAnUnderflow) {
  ToReady();
  StartPlayback();
  Pause();
  StartPlayback();
  PortState(PlayerState::kPresenting);
  PortState(PlayerState::kReady);
  PortState(PlayerState::kPresenting);
  Pull();
  EXPECT_EQ(machine_->GetState(), S::kPlaying);
}

TEST_F(MachineTest, UnderflowWhilePausedIsNotReported) {
  ToPlaying();
  Pause();
  Pull();
  PortState(PlayerState::kReady);
  EXPECT_TRUE(Pull().empty());
}

TEST_F(MachineTest, StarvedPortBuffersUntilThePortIsReadyAgain) {
  ToPlaying();
  PortState(PlayerState::kStarved);
  EXPECT_EQ(Pull(), (Names{"timeupdate", "waiting"}));
  EXPECT_EQ(machine_->GetState(), S::kBuffering);
  EXPECT_EQ(machine_->GetReadyState(), ReadyState::kHaveCurrentData);
  EXPECT_FALSE(machine_->IsPaused());
  EXPECT_EQ(Fake()->Rates(), (std::vector<double>{0.0, 1.0, 0.0}));
  Feed(1);
  EXPECT_EQ(machine_->GetState(), S::kBuffering);
  EXPECT_EQ(machine_->GetReadyState(), ReadyState::kHaveCurrentData);
  EXPECT_EQ(Fake()->Rates(), (std::vector<double>{0.0, 1.0, 0.0}));
  Pull();
  PortState(PlayerState::kReady);
  EXPECT_EQ(Pull(), (Names{"canplay", "playing", "canplaythrough"}));
  EXPECT_EQ(machine_->GetState(), S::kPlaying);
  EXPECT_EQ(Fake()->Rates(), (std::vector<double>{0.0, 1.0, 0.0, 1.0}));
}

TEST_F(MachineTest, StarvationWhilePausedSettlesInPausedOnceReady) {
  ToPlaying();
  Pause();
  Pull();
  PortState(PlayerState::kStarved);
  EXPECT_TRUE(Pull().empty());
  EXPECT_EQ(machine_->GetState(), S::kBuffering);
  EXPECT_EQ(machine_->GetReadyState(), ReadyState::kHaveCurrentData);
  PortState(PlayerState::kReady);
  EXPECT_EQ(Pull(), (Names{"canplay", "canplaythrough"}));
  EXPECT_EQ(machine_->GetState(), S::kPaused);
  EXPECT_EQ(Fake()->Rates().back(), 0.0);
}

TEST_F(MachineTest, StarvedIsIgnoredUnlessThePortWasPresenting) {
  ToReady();
  const ReadyState before = machine_->GetReadyState();
  PortState(PlayerState::kStarved);
  EXPECT_TRUE(Pull().empty());
  EXPECT_EQ(machine_->GetState(), S::kReady);
  EXPECT_EQ(machine_->GetReadyState(), before);
}

TEST_F(MachineTest, SeekWhileStarvedAbandonsTheStall) {
  ToPlaying();
  PortState(PlayerState::kStarved);
  Pull();
  Seek(100);
  EXPECT_EQ(machine_->GetState(), S::kSeeking);
  EXPECT_EQ(Pull(), (Names{"seeking"}));
  Preroll();
  EXPECT_EQ(machine_->GetState(), S::kPlaying);
}

size_t RequestsFor(const test::SourceControl& source, uint32_t track) {
  return static_cast<size_t>(std::ranges::count_if(
      source.requests,
      [track](const auto& request) { return request.track_id == track; }));
}

TEST_F(MachineTest, FetchingStopsAtTheForwardGoalWithoutAnyPortGrant) {
  Create();
  PreloadAuto();
  Load(10000);
  Open();
  EXPECT_EQ(RequestsFor(*source_, kVideoTrack), 4);
  EXPECT_EQ(RequestsFor(*source_, kAudioTrack), 4);
  EXPECT_TRUE(Fake()->Samples().empty());
  env_.FastForwardBy(absl::Seconds(5));
  EXPECT_EQ(source_->requests.size(), 8);
  Do([this] {
    ASSERT_TRUE(machine_->GetBufferedRange().has_value());
    EXPECT_EQ(machine_->GetBufferedRange()->end,
              MediaTime::FromMilliseconds(1200));
  });
}

TEST_F(MachineTest, AtMostOneRequestIsOutstandingPerTrack) {
  Create();
  PreloadAuto();
  Load(10000);
  source_->Hold();
  Open();
  ASSERT_EQ(source_->requests.size(), 2);
  Do([this] {
    machine_->SetPreload(player::Preload::kAuto);
    EXPECT_TRUE(machine_->SetPlaybackRate(1.0).ok());
  });
  PortState(PlayerState::kReady);
  Grant(kVideoTrack);
  Grant(kAudioTrack);
  EXPECT_EQ(source_->requests.size(), 2);
  DeliverBatch(kVideoTrack, 1);
  EXPECT_EQ(source_->requests.size(), 2);
  DeliverBatch(kVideoTrack, 2);
  ASSERT_EQ(source_->requests.size(), 3);
  EXPECT_EQ(source_->requests[2].track_id, kVideoTrack);
  EXPECT_EQ(RequestsFor(*source_, kAudioTrack), 1);
}

TEST_F(MachineTest, RequestsResumeWhenThePlayheadAdvancesWithoutAGrant) {
  Create();
  PreloadAuto();
  Load(10000);
  Open();
  PortState(PlayerState::kReady);
  StartPlayback();
  PortState(PlayerState::kPresenting);
  ASSERT_EQ(source_->requests.size(), 8);
  SetMediaTime(600);
  env_.FastForwardBy(absl::Milliseconds(config_.timeupdate_interval_ms));
  ASSERT_EQ(source_->requests.size(), 12);
  EXPECT_EQ(source_->requests[8].ticket, Fake()->Ticket());
  EXPECT_TRUE(Fake()->Samples().empty());
  EXPECT_FALSE(machine_->GetError().has_value());
}

TEST_F(MachineTest, ThePortCanNeverStopOrStartARequest) {
  Create();
  PreloadAuto();
  Load(10000);
  Open();
  const size_t before = source_->requests.size();
  for (int round = 0; round < 4; ++round) {
    Grant(kVideoTrack);
    Grant(kAudioTrack);
  }
  EXPECT_EQ(source_->requests.size(), before);
  EXPECT_EQ(Fake()->Samples().size(), 24);
}

TEST_F(MachineTest, AWriteNeverExceedsItsGrant) {
  Create();
  Load();
  source_->Hold();
  Open();
  DeliverBatch(kVideoTrack, 3);
  Grant(kVideoTrack, 2);
  EXPECT_EQ(Fake()->Samples().size(), 2);
  Grant(kVideoTrack, 5);
  EXPECT_EQ(Fake()->Samples().size(), 3);
  EXPECT_FALSE(machine_->GetError().has_value());
}

TEST_F(MachineTest, AGrantAtTheEndOfATrackCarriesEndOfStream) {
  Create();
  Load(300);
  Open();
  Grant(kVideoTrack, 5);
  EXPECT_EQ(Fake()->Samples().size(), 3);
  Do([this] { EXPECT_TRUE(Fake()->RequestData(kVideoTrack, 1).ok()); });
  EXPECT_FALSE(machine_->GetError().has_value());
  Do([this] { EXPECT_FALSE(Fake()->RequestData(kVideoTrack, 1).ok()); });
}

TEST_F(MachineTest, AnEndOfStreamWaitsForAGrantAndIsNeverDropped) {
  Create();
  Load(300);
  source_->Hold();
  Open();
  DeliverBatch(kVideoTrack, 3);
  Do([this] { source_->sink->OnEndOfStream(1, kVideoTrack); });
  Grant(kVideoTrack, 3);
  Grant(kVideoTrack, 3);
  EXPECT_EQ(Fake()->Samples().size(), 3);
  Do([this] { EXPECT_FALSE(Fake()->RequestData(kVideoTrack, 1).ok()); });
  EXPECT_FALSE(machine_->GetError().has_value());
}

TEST_F(MachineTest, TheRebufferThresholdIsReachableWithASmallPortGrant) {
  config_.buffer.forward_goal_ms = 8000;
  config_.buffer.start_threshold_ms = 200;
  config_.buffer.rebuffer_threshold_ms = 4000;
  Create();
  PreloadAuto();
  Load(20000);
  Open();
  PortState(PlayerState::kReady);
  StartPlayback();
  PortState(PlayerState::kPresenting);
  Pull();
  ASSERT_EQ(machine_->GetReadyState(), ReadyState::kHaveEnoughData);
  source_->Hold();
  SetMediaTime(8100);
  PortState(PlayerState::kStarved);
  EXPECT_EQ(machine_->GetReadyState(), ReadyState::kHaveCurrentData);
  EXPECT_EQ(Fake()->Rates().back(), 0.0);
  for (int round = 0; round < 3; ++round) {
    DeliverQueued();
    Grant(kVideoTrack, 3);
    Grant(kAudioTrack, 3);
  }
  PortState(PlayerState::kReady);
  EXPECT_EQ(machine_->GetReadyState(), ReadyState::kHaveCurrentData);
  EXPECT_EQ(Fake()->Rates().back(), 0.0);
  for (int round = 0; round < 12; ++round) {
    DeliverQueued();
  }
  EXPECT_EQ(machine_->GetReadyState(), ReadyState::kHaveEnoughData);
  EXPECT_EQ(machine_->GetState(), S::kPlaying);
  EXPECT_EQ(Fake()->Rates().back(), 1.0);
}

TEST_F(MachineTest,
       FallingBelowTheRebufferThresholdWhilePresentingDoesNotStall) {
  ToPlayingWithALongBuffer();
  const std::size_t rates = Fake()->Rates().size();
  source_->Hold();
  SetMediaTime(5000);
  Tick();
  EXPECT_LT(Ahead(), config_.buffer.rebuffer_threshold_ms);
  EXPECT_EQ(machine_->GetReadyState(), ReadyState::kHaveEnoughData);
  SetMediaTime(8100);
  Tick();
  EXPECT_EQ(machine_->GetReadyState(), ReadyState::kHaveFutureData);
  EXPECT_EQ(machine_->GetState(), S::kPlaying);
  EXPECT_EQ(Fake()->Rates().size(), rates);
  EXPECT_EQ(Fake()->Rates().back(), 1.0);
  const Names names = Pull();
  EXPECT_EQ(std::ranges::count(names, "waiting"), 0);
  EXPECT_EQ(std::ranges::count(names, "canplay"), 0);
}

TEST_F(MachineTest,
       CrossingTheRebufferThresholdBackAndForthOnlyFiresCanPlayThrough) {
  ToPlayingWithALongBuffer();
  source_->Hold();
  const std::int64_t end_ms =
      machine_->GetBufferedRange()->end.InMicroseconds() / 1000;
  for (int round = 0; round < 3; ++round) {
    SetMediaTime(end_ms - 50);
    Tick();
    ASSERT_EQ(machine_->GetReadyState(), ReadyState::kHaveFutureData);
    EXPECT_EQ(WithoutTimeUpdates(Pull()), Names{});
    SetMediaTime(end_ms - 5000);
    Tick();
    ASSERT_EQ(machine_->GetReadyState(), ReadyState::kHaveEnoughData);
    EXPECT_EQ(WithoutTimeUpdates(Pull()), (Names{"canplaythrough"}));
  }
  EXPECT_EQ(Fake()->Rates(), (std::vector<double>{0.0, 1.0}));
}

TEST_F(MachineTest, StarvationNeedsTheRebufferThresholdAndAReadyPortToResume) {
  ToPlayingWithALongBuffer();
  source_->Hold();
  SetMediaTime(8100);
  PortState(PlayerState::kStarved);
  EXPECT_EQ(Pull(), (Names{"timeupdate", "waiting"}));
  EXPECT_EQ(machine_->GetReadyState(), ReadyState::kHaveCurrentData);
  EXPECT_EQ(Fake()->Rates().back(), 0.0);
  for (int round = 0; round < 8; ++round) {
    DeliverQueued();
    Feed(1);
  }
  EXPECT_EQ(machine_->GetReadyState(), ReadyState::kHaveCurrentData);
  PortState(PlayerState::kReady);
  EXPECT_GE(Ahead(), config_.buffer.start_threshold_ms);
  EXPECT_LT(Ahead(), config_.buffer.rebuffer_threshold_ms);
  EXPECT_EQ(machine_->GetReadyState(), ReadyState::kHaveCurrentData);
  EXPECT_EQ(Fake()->Rates().back(), 0.0);
  for (int round = 0; round < 12; ++round) {
    DeliverQueued();
  }
  EXPECT_GE(Ahead(), config_.buffer.rebuffer_threshold_ms);
  EXPECT_GE(machine_->GetReadyState(), ReadyState::kHaveFutureData);
  EXPECT_EQ(Fake()->Rates().back(), 1.0);
  EXPECT_EQ(Pull(), (Names{"canplay", "playing", "canplaythrough"}));
}

TEST_F(MachineTest, AfterResumingFromStarvationTheBufferMayShrinkAgain) {
  ToPlayingWithALongBuffer();
  source_->Hold();
  SetMediaTime(8100);
  PortState(PlayerState::kStarved);
  for (int round = 0; round < 20; ++round) {
    DeliverQueued();
    Feed(1);
  }
  PortState(PlayerState::kReady);
  PortState(PlayerState::kPresenting);
  Pull();
  ASSERT_GE(machine_->GetReadyState(), ReadyState::kHaveFutureData);
  SetMediaTime((machine_->GetBufferedRange()->end.InMicroseconds() / 1000) -
               50);
  Tick();
  EXPECT_EQ(machine_->GetReadyState(), ReadyState::kHaveFutureData);
  EXPECT_EQ(machine_->GetState(), S::kPlaying);
  EXPECT_EQ(Fake()->Rates().back(), 1.0);
}

TEST_F(MachineTest, ASeekResumesAtTheStartThresholdAfterPlaybackStarted) {
  ToPlayingWithALongBuffer();
  source_->Hold();
  Seek(15000);
  SetMediaTime(15000);
  Pull();
  DeliverQueued();
  PortState(PlayerState::kReady);
  EXPECT_LT(Ahead(), config_.buffer.rebuffer_threshold_ms);
  EXPECT_GE(Ahead(), config_.buffer.start_threshold_ms);
  EXPECT_GE(machine_->GetReadyState(), ReadyState::kHaveFutureData);
  EXPECT_EQ(machine_->GetState(), S::kPlaying);
}

TEST_F(MachineTest, ASeekDuringStarvationResumesAtTheStartThreshold) {
  ToPlayingWithALongBuffer();
  source_->Hold();
  SetMediaTime(8100);
  PortState(PlayerState::kStarved);
  Pull();
  Seek(15000);
  SetMediaTime(15000);
  Pull();
  DeliverQueued();
  PortState(PlayerState::kReady);
  EXPECT_LT(Ahead(), config_.buffer.rebuffer_threshold_ms);
  EXPECT_GE(machine_->GetReadyState(), ReadyState::kHaveFutureData);
  EXPECT_EQ(machine_->GetState(), S::kPlaying);
}

TEST_F(MachineTest, WritesAloneDoNotResumeAStarvedPlayer) {
  ToPlaying();
  PortState(PlayerState::kStarved);
  Pull();
  Feed(3);
  EXPECT_EQ(machine_->GetReadyState(), ReadyState::kHaveCurrentData);
  EXPECT_EQ(Fake()->Rates().back(), 0.0);
  PortState(PlayerState::kReady);
  EXPECT_GE(machine_->GetReadyState(), ReadyState::kHaveFutureData);
  EXPECT_EQ(Fake()->Rates().back(), 1.0);
}

TEST_F(MachineTest, APositiveRateWaitsForFutureData) {
  Create();
  Load();
  source_->Hold();
  Open();
  StartPlayback();
  DeliverBatch(kVideoTrack, 1);
  DeliverBatch(kAudioTrack, 1);
  PortState(PlayerState::kReady);
  EXPECT_EQ(machine_->GetReadyState(), ReadyState::kHaveCurrentData);
  EXPECT_EQ(Fake()->Rates(), (std::vector<double>{0.0}));
  DeliverBatch(kVideoTrack, 2);
  DeliverBatch(kAudioTrack, 2);
  EXPECT_EQ(machine_->GetReadyState(), ReadyState::kHaveFutureData);
  EXPECT_EQ(Fake()->Rates(), (std::vector<double>{0.0, 1.0}));
}

TEST_F(MachineTest, AReadyReportWhilePresentingIsNotAnUnderflow) {
  ToPlaying();
  PortState(PlayerState::kReady);
  EXPECT_EQ(machine_->GetState(), S::kPlaying);
  EXPECT_GE(machine_->GetReadyState(), ReadyState::kHaveFutureData);
  EXPECT_EQ(Fake()->Rates(), (std::vector<double>{0.0, 1.0}));
}

TEST_F(MachineTest, AClipLongerThanTheForwardGoalPlaysToTheEnd) {
  Create();
  PreloadAuto();
  Load(3000);
  Open();
  PortState(PlayerState::kReady);
  StartPlayback();
  PortState(PlayerState::kPresenting);
  for (int64_t position = 0; position <= 3000; position += 300) {
    SetMediaTime(position);
    env_.FastForwardBy(absl::Milliseconds(config_.timeupdate_interval_ms));
    TryGrant(kVideoTrack, 3);
    TryGrant(kAudioTrack, 3);
  }
  TryGrant(kVideoTrack, 3);
  TryGrant(kAudioTrack, 3);
  EXPECT_EQ(Fake()->Samples().size(), 60);
  EXPECT_EQ(machine_->GetNetworkState(), NetworkState::kIdle);
  EXPECT_TRUE(machine_->IsEnded());
  EXPECT_FALSE(machine_->GetError().has_value());
  Do([this] {
    EXPECT_FALSE(Fake()->RequestData(kVideoTrack, 1).ok());
    EXPECT_FALSE(Fake()->RequestData(kAudioTrack, 1).ok());
  });
}

TEST_F(MachineTest, AClipAsLongAsTheForwardGoalEnds) {
  Create();
  PreloadAuto();
  Load(1000);
  Open();
  EXPECT_EQ(machine_->GetNetworkState(), NetworkState::kIdle);
  Feed(5);
  EXPECT_EQ(Fake()->Samples().size(), 20);
  EXPECT_FALSE(machine_->GetError().has_value());
  Do([this] {
    EXPECT_FALSE(Fake()->RequestData(kVideoTrack, 1).ok());
    EXPECT_FALSE(Fake()->RequestData(kAudioTrack, 1).ok());
  });
}

TEST_F(MachineTest, BufferedFollowsTheSampleStoreAndASeekClearsIt) {
  Create();
  PreloadAuto();
  Load(10000);
  Open();
  Do([this] {
    ASSERT_TRUE(machine_->GetBufferedRange().has_value());
    EXPECT_EQ(machine_->GetBufferedRange()->start, MediaTime::Zero());
    EXPECT_EQ(machine_->GetBufferedRange()->end,
              MediaTime::FromMilliseconds(1200));
  });
  source_->Hold();
  Seek(5000);
  Do([this] { EXPECT_FALSE(machine_->GetBufferedRange().has_value()); });
  DeliverQueued();
  Do([this] {
    ASSERT_TRUE(machine_->GetBufferedRange().has_value());
    EXPECT_EQ(machine_->GetBufferedRange()->start,
              MediaTime::FromMilliseconds(5000));
    EXPECT_EQ(machine_->GetBufferedRange()->end,
              MediaTime::FromMilliseconds(5300));
  });
}

TEST_F(MachineTest, PreloadMetadataOnlyFetchesWhatReadinessNeedsWhilePaused) {
  Create();
  Load(10000);
  Open();
  EXPECT_EQ(RequestsFor(*source_, kVideoTrack), 2);
  EXPECT_EQ(RequestsFor(*source_, kAudioTrack), 2);
  StartPlayback();
  PortState(PlayerState::kReady);
  EXPECT_EQ(RequestsFor(*source_, kVideoTrack), 4);
  EXPECT_EQ(RequestsFor(*source_, kAudioTrack), 4);
}

TEST_F(MachineTest, PreloadAutoFetchesToTheGoalWhilePaused) {
  Create();
  PreloadAuto();
  Load(10000);
  Open();
  EXPECT_EQ(RequestsFor(*source_, kVideoTrack), 4);
  EXPECT_TRUE(machine_->IsPaused());
}

TEST_F(MachineTest, TheByteBudgetStopsFetchingUntilReadSamplesAreEvicted) {
  config_.buffer.video_max_bytes = 20;
  Create();
  PreloadAuto();
  Load(10000);
  Open();
  EXPECT_EQ(RequestsFor(*source_, kVideoTrack), 2);
  EXPECT_EQ(RequestsFor(*source_, kAudioTrack), 4);
  PortState(PlayerState::kReady);
  StartPlayback();
  PortState(PlayerState::kPresenting);
  Grant(kVideoTrack, 3);
  EXPECT_EQ(RequestsFor(*source_, kVideoTrack), 2);
  SetMediaTime(300);
  env_.FastForwardBy(absl::Milliseconds(config_.timeupdate_interval_ms));
  EXPECT_EQ(RequestsFor(*source_, kVideoTrack), 3);
  EXPECT_FALSE(machine_->GetError().has_value());
}

TEST_F(MachineTest, MemoryPressureEvictsTheBackBufferAndStopsFetching) {
  config_.buffer.forward_goal_ms = 4000;
  config_.buffer.back_goal_ms = 60000;
  Create();
  PreloadAuto();
  Load(10000);
  Open();
  PortState(PlayerState::kReady);
  StartPlayback();
  PortState(PlayerState::kPresenting);
  Feed(2);
  SetMediaTime(1000);
  const size_t before = RequestsFor(*source_, kVideoTrack);
  EXPECT_TRUE(
      port_.SignalMemoryPressure(penumbra::MemoryPressure::kCritical).ok());
  env_.RunUntilIdle();
  env_.FastForwardBy(absl::Milliseconds(config_.timeupdate_interval_ms));
  EXPECT_EQ(RequestsFor(*source_, kVideoTrack), before);
  Do([this] {
    ASSERT_TRUE(machine_->GetBufferedRange().has_value());
    EXPECT_GE(machine_->GetBufferedRange()->start,
              MediaTime::FromMilliseconds(500));
  });
  EXPECT_TRUE(
      port_.SignalMemoryPressure(penumbra::MemoryPressure::kNormal).ok());
  env_.RunUntilIdle();
  EXPECT_GT(RequestsFor(*source_, kVideoTrack), before);
}

TEST_F(MachineTest, TheConfiguredBufferSurvivesConstruction) {
  config_.buffer.forward_goal_ms = 5000;
  config_.buffer.back_goal_ms = 2000;
  config_.buffer.video_max_bytes = 4096;
  config_.buffer.audio_max_bytes = 2048;
  Create();
  Do([this] {
    const BufferManager::Config buffer = machine_->GetBufferConfig();
    EXPECT_EQ(buffer.forward_goal_ms, 5000);
    EXPECT_EQ(buffer.back_goal_ms, 2000);
    EXPECT_EQ(buffer.video_max_bytes, 4096U);
    EXPECT_EQ(buffer.audio_max_bytes, 2048U);
  });
}

TEST_F(MachineTest, TheFetchBatchSizeIsValidated) {
  PlaybackStateMachine::Config config = config_;
  config.fetch_batch_samples = 0;
  EXPECT_FALSE(PlaybackStateMachine::ValidateConfig(config).ok());
  config.fetch_batch_samples = PlaybackStateMachine::kMaxFetchBatchSamples + 1;
  EXPECT_FALSE(PlaybackStateMachine::ValidateConfig(config).ok());
  config.fetch_batch_samples = PlaybackStateMachine::kDefaultFetchBatchSamples;
  EXPECT_TRUE(PlaybackStateMachine::ValidateConfig(config).ok());
}

TEST_F(MachineTest, ASourceAnswersWithEndOfStreamForAnEmptyRequest) {
  Create();
  Load(0);
  Open();
  EXPECT_EQ(machine_->GetNetworkState(), NetworkState::kIdle);
  EXPECT_FALSE(machine_->GetError().has_value());
}

TEST_F(MachineTest, OpenFailureBeforeMetadataIsSourceNotSupported) {
  Create();
  Load();
  Do([this] {
    source_->FailOpen(Detail(base::ErrorCode::kNetworkRequestFailed));
  });
  EXPECT_EQ(Pull(), (Names{"loadstart", "error"}));
  ASSERT_TRUE(machine_->GetError().has_value());
  EXPECT_EQ(machine_->GetError()->code, MediaErrorCode::kSrcNotSupported);
  EXPECT_EQ(machine_->GetError()->detail.code,
            base::ErrorCode::kNetworkRequestFailed);
  EXPECT_EQ(machine_->GetNetworkState(), NetworkState::kNoSource);
  EXPECT_EQ(machine_->GetState(), S::kError);
  EXPECT_EQ(PulledEvent("error").state.error, MediaErrorCode::kSrcNotSupported);
  EXPECT_TRUE(source_->closed);
}

TEST_F(MachineTest, PendingPlayIsRejectedWithNotSupportedAfterTheErrorEvent) {
  Create();
  Load();
  StartPlayback();
  Pull();
  Do([this] {
    source_->FailOpen(Detail(base::ErrorCode::kNetworkRequestFailed));
  });
  EXPECT_EQ(Pull(), (Names{"error", "play:not-supported"}));
  EXPECT_EQ(play_results_,
            (std::vector<PlayResultCode>{PlayResultCode::kNotSupported}));
}

TEST_F(MachineTest, PlayAfterSourceNotSupportedRejectsImmediately) {
  Reach(S::kError);
  Pull();
  StartPlayback();
  EXPECT_EQ(Pull(), (Names{"play:not-supported"}));
}

TEST_F(MachineTest, UnsupportedStreamAtPortCreationFailsTheResource) {
  Create();
  Load();
  port_.FailNextCreate(absl::UnimplementedError("codec"));
  Open();
  EXPECT_EQ(Pull(), (Names{"loadstart", "error"}));
  EXPECT_EQ(machine_->GetError()->code, MediaErrorCode::kSrcNotSupported);
  EXPECT_EQ(machine_->GetError()->detail.code,
            base::ErrorCode::kCodecUnsupported);
  EXPECT_EQ(machine_->GetReadyState(), ReadyState::kHaveNothing);
  EXPECT_EQ(port_.ActivePlayers(), 0);
}

TEST_F(MachineTest, PortExhaustionFailsWithDecoderInitialization) {
  Create();
  Load();
  port_.FailNextCreate(absl::ResourceExhaustedError("limit"));
  Open();
  EXPECT_EQ(machine_->GetError()->detail.code,
            base::ErrorCode::kDecoderInitializationFailed);
}

TEST_F(MachineTest, SourceWithoutPlayableStreamsFails) {
  Create();
  Load();
  source_->description.streams.clear();
  Open();
  EXPECT_EQ(machine_->GetError()->detail.code,
            base::ErrorCode::kCodecUnsupported);
  EXPECT_EQ(port_.PlayersCreated(), 0);
}

TEST_F(MachineTest, FatalPortErrorAfterMetadataSetsMediaError) {
  ToReady();
  Do([this] {
    ASSERT_TRUE(
        Fake()
            ->ReportError({.status = absl::InternalError("decoder"),
                           .category = penumbra::PortErrorCategory::kDecode,
                           .recovery = penumbra::RecoveryHint::kFatal})
            .ok());
  });
  EXPECT_EQ(Pull(), (Names{"error"}));
  EXPECT_EQ(machine_->GetError()->code, MediaErrorCode::kDecode);
  EXPECT_EQ(machine_->GetError()->detail.code, base::ErrorCode::kMediaCorrupt);
  EXPECT_EQ(machine_->GetNetworkState(), NetworkState::kIdle);
  EXPECT_EQ(machine_->GetState(), S::kError);
  EXPECT_EQ(port_.ActivePlayers(), 0);
  EXPECT_TRUE(source_->closed);
}

struct PortErrorMapping {
  penumbra::PortErrorCategory category;
  absl::StatusCode status;
  base::ErrorCode code;
};

class PortErrorMappingTest
    : public MachineTest,
      public ::testing::WithParamInterface<PortErrorMapping> {};

TEST_P(PortErrorMappingTest, NetworkAndSourceErrorsMapByStatus) {
  ToReady();
  Do([this] {
    ASSERT_TRUE(
        Fake()
            ->ReportError({.status = absl::Status(GetParam().status, "port"),
                           .category = GetParam().category,
                           .recovery = penumbra::RecoveryHint::kFatal})
            .ok());
  });
  ASSERT_TRUE(machine_->GetError().has_value());
  EXPECT_EQ(machine_->GetError()->detail.code, GetParam().code);
}

INSTANTIATE_TEST_SUITE_P(
    Categories, PortErrorMappingTest,
    ::testing::Values(PortErrorMapping{penumbra::PortErrorCategory::kNetwork,
                                       absl::StatusCode::kDeadlineExceeded,
                                       base::ErrorCode::kNetworkTimeout},
                      PortErrorMapping{penumbra::PortErrorCategory::kNetwork,
                                       absl::StatusCode::kPermissionDenied,
                                       base::ErrorCode::kNetworkAccessDenied},
                      PortErrorMapping{penumbra::PortErrorCategory::kNetwork,
                                       absl::StatusCode::kUnauthenticated,
                                       base::ErrorCode::kNetworkAccessDenied},
                      PortErrorMapping{penumbra::PortErrorCategory::kNetwork,
                                       absl::StatusCode::kNotFound,
                                       base::ErrorCode::kSourceNotFound},
                      PortErrorMapping{penumbra::PortErrorCategory::kNetwork,
                                       absl::StatusCode::kUnavailable,
                                       base::ErrorCode::kNetworkRequestFailed},
                      PortErrorMapping{penumbra::PortErrorCategory::kSource,
                                       absl::StatusCode::kUnimplemented,
                                       base::ErrorCode::kSourceTypeUnsupported},
                      PortErrorMapping{penumbra::PortErrorCategory::kSource,
                                       absl::StatusCode::kDataLoss,
                                       base::ErrorCode::kMediaCorrupt},
                      PortErrorMapping{penumbra::PortErrorCategory::kSource,
                                       absl::StatusCode::kInvalidArgument,
                                       base::ErrorCode::kManifestInvalid}));

class RefusedChangeTest : public MachineTest {
 protected:
  void ToPlayingBeforeACodecChange() {
    port_.SetDeferredEndReports(true);
    Create();
    Load();
    source_->Hold();
    Open();
    DeliverQueued();
    auto hevc = std::make_shared<penumbra::StreamInfo>(VideoStream().info);
    hevc->codec = penumbra::CodecId::kHevc;
    hevc->codec_string = "hvc1.2.4.L123.B0";
    source_->pending_configuration[kVideoTrack] = std::move(hevc);
    DeliverQueued();
    Feed(1);
    PortState(PlayerState::kReady);
    StartPlayback();
    PortState(PlayerState::kPresenting);
    Pull();
    ASSERT_EQ(WrittenMs(kVideoTrack, 0), (std::vector<int64_t>{0, 100, 200}));
  }

  void ToDrainingTheOldPort() {
    ToPlayingBeforeACodecChange();
    Grant(kVideoTrack);
    ASSERT_EQ(port_.PlayersCreated(), 1);
    ASSERT_TRUE(Fake()->InputEnded(kVideoTrack));
  }

  [[nodiscard]] penumbra::CodecId OpenedVideoCodec() {
    return Fake()->Config().streams.front().info.codec;
  }

  void ExpectResumedWithTheNewCodecFrom(int64_t ms) {
    ASSERT_EQ(port_.PlayersCreated(), 2);
    ASSERT_FALSE(machine_->GetError().has_value());
    EXPECT_EQ(OpenedVideoCodec(), penumbra::CodecId::kHevc);
    Grant(kVideoTrack);
    Grant(kAudioTrack);
    ASSERT_FALSE(WrittenMs(kVideoTrack, 0).empty());
    EXPECT_EQ(WrittenMs(kVideoTrack, 0).front(), ms);
    EXPECT_EQ(WrittenMs(kAudioTrack, 0).front(), ms);
    EXPECT_EQ(Fake()->Samples().front().config_change, nullptr);
    EXPECT_EQ(port_.PlayersCreated(), 2);
  }
};

TEST_F(RefusedChangeTest, ThePortDrainsBeforeItIsRecreatedForTheNewCodec) {
  ToDrainingTheOldPort();
  EXPECT_EQ(WrittenMs(kVideoTrack, 0), (std::vector<int64_t>{0, 100, 200}));
  Grant(kAudioTrack);
  EXPECT_EQ(WrittenMs(kAudioTrack, 0).back(), 500);
  PortState(PlayerState::kEndOfStream, kVideoTrack);
  ExpectResumedWithTheNewCodecFrom(300);
}

TEST_F(RefusedChangeTest, TheSamplesBeforeTheChangeReachTheOldPort) {
  port_.SetDeferredEndReports(true);
  Create();
  Load();
  source_->Hold();
  Open();
  DeliverQueued();
  auto hevc = std::make_shared<penumbra::StreamInfo>(VideoStream().info);
  hevc->codec = penumbra::CodecId::kHevc;
  source_->pending_configuration[kVideoTrack] = std::move(hevc);
  DeliverQueued();
  Grant(kVideoTrack, 6);
  EXPECT_EQ(WrittenMs(kVideoTrack, 0), (std::vector<int64_t>{0, 100, 200}));
  EXPECT_FALSE(Fake()->InputEnded(kVideoTrack));
  Grant(kVideoTrack, 6);
  EXPECT_TRUE(Fake()->InputEnded(kVideoTrack));
  EXPECT_EQ(port_.PlayersCreated(), 1);
}

TEST_F(RefusedChangeTest, AnAggregateEndOfStreamDoesNotEndPlayback) {
  ToDrainingTheOldPort();
  PortState(PlayerState::kEndOfStream);
  const Names events = Pull();
  EXPECT_EQ(std::ranges::count(events, "ended"), 0);
  ExpectResumedWithTheNewCodecFrom(300);
}

TEST_F(RefusedChangeTest, AStarvedPortIsRecreatedWithoutItsEndReport) {
  ToDrainingTheOldPort();
  PortState(PlayerState::kStarved);
  ExpectResumedWithTheNewCodecFrom(300);
}

TEST_F(RefusedChangeTest, SamplesThatArriveWhileDrainingAreKept) {
  ToDrainingTheOldPort();
  DeliverQueued();
  PortState(PlayerState::kEndOfStream, kVideoTrack);
  ASSERT_EQ(port_.PlayersCreated(), 2);
  Grant(kVideoTrack, 6);
  EXPECT_EQ(WrittenMs(kVideoTrack, 0),
            (std::vector<int64_t>{300, 400, 500, 600, 700, 800}));
}

TEST_F(RefusedChangeTest, APortThatHoldsNoneOfTheTrackIsRecreatedAtOnce) {
  ToPlayingBeforeACodecChange();
  Seek(400);
  Grant(kVideoTrack);
  ExpectResumedWithTheNewCodecFrom(400);
}

TEST_F(RefusedChangeTest, ASeekAbandonsTheDrain) {
  ToDrainingTheOldPort();
  Seek(0);
  PortState(PlayerState::kStarved);
  const size_t before = Fake()->Samples().size();
  Grant(kVideoTrack);
  EXPECT_EQ(WrittenMs(kVideoTrack, before),
            (std::vector<int64_t>{0, 100, 200}));
  EXPECT_EQ(port_.PlayersCreated(), 1);
  EXPECT_FALSE(machine_->GetError().has_value());
}

TEST_F(RefusedChangeTest, ALaterRecreationOpensWithTheNewCodec) {
  ToDrainingTheOldPort();
  PortState(PlayerState::kEndOfStream, kVideoTrack);
  ASSERT_EQ(port_.PlayersCreated(), 2);
  Grant(kVideoTrack);
  SetMediaTime(1500);
  Do([this] { ReportRecreate(Fake()); });
  ASSERT_EQ(port_.PlayersCreated(), 3);
  EXPECT_EQ(OpenedVideoCodec(), penumbra::CodecId::kHevc);
}

TEST_F(RefusedChangeTest, SeekingAcrossTheChangeIsNotAFault) {
  ToPlayingBeforeACodecChange();
  Pause();
  for (int round = 0; round < 6; ++round) {
    Seek(round % 2 == 0 ? 400 : 0);
    Grant(kVideoTrack);
    Grant(kVideoTrack);
    ASSERT_FALSE(machine_->GetError().has_value()) << round;
  }
  EXPECT_GT(port_.PlayersCreated(), 3);
}

TEST_F(MachineTest, AFatalPortErrorNamesThePortMessage) {
  ToReady();
  Do([this] {
    ASSERT_TRUE(
        Fake()
            ->ReportError({.status = absl::InternalError("renderer failed"),
                           .category = penumbra::PortErrorCategory::kOutput,
                           .recovery = penumbra::RecoveryHint::kFatal})
            .ok());
  });
  ASSERT_TRUE(machine_->GetError().has_value());
  EXPECT_EQ(machine_->GetError()->detail.context.at("port_message"),
            "renderer failed");
}

TEST_F(MachineTest, PortErrorKeepsAnAttachedErrorDetail) {
  ToReady();
  const base::UrlRedactor redactor;
  const auto status = base::AttachErrorDetail(
      absl::PermissionDeniedError("license"),
      Detail(base::ErrorCode::kDrmLicenseDenied), redactor);
  Do([this, &status] {
    ASSERT_TRUE(
        Fake()
            ->ReportError({.status = status,
                           .category = penumbra::PortErrorCategory::kPlatform,
                           .recovery = penumbra::RecoveryHint::kFatal})
            .ok());
  });
  EXPECT_EQ(machine_->GetError()->detail.code,
            base::ErrorCode::kDrmLicenseDenied);
}

TEST_F(MachineTest, TransientPortErrorIsOnlyTelemetry) {
  ToPlaying();
  Do([this] {
    ASSERT_TRUE(
        Fake()
            ->ReportError({.status = absl::UnavailableError("blip"),
                           .category = penumbra::PortErrorCategory::kOutput,
                           .recovery = penumbra::RecoveryHint::kTransient})
            .ok());
  });
  EXPECT_TRUE(Pull().empty());
  EXPECT_FALSE(machine_->GetError().has_value());
  EXPECT_EQ(machine_->GetState(), S::kPlaying);
}

class RefusedStartTest : public MachineTest {
 protected:
  void Refuse() {
    Do([this] {
      ASSERT_TRUE(
          Fake()
              ->ReportError(
                  {.status = absl::PermissionDeniedError("needs a gesture"),
                   .category = penumbra::PortErrorCategory::kPlatform,
                   .recovery = penumbra::RecoveryHint::kTransient})
              .ok());
    });
  }

  void ToReadyOnARefusingPort() {
    port_.SetMayRefuseStart(true);
    ToReady();
  }
};

TEST_F(RefusedStartTest, ARefusedStartPausesAndRejectsThePlay) {
  ToReadyOnARefusingPort();
  StartPlayback();
  EXPECT_EQ(Pull(), (Names{"play", "playing"}));
  EXPECT_TRUE(play_results_.empty());
  EXPECT_EQ(Fake()->Rates(), (std::vector<double>{0.0, 1.0}));
  Refuse();
  EXPECT_EQ(Pull(), (Names{"timeupdate", "pause", "play:not-allowed"}));
  EXPECT_TRUE(PulledEvent("pause").state.paused);
  EXPECT_EQ(play_results_,
            (std::vector<PlayResultCode>{PlayResultCode::kNotAllowed}));
  EXPECT_TRUE(machine_->IsPaused());
  EXPECT_FALSE(machine_->GetError().has_value());
  EXPECT_EQ(machine_->GetState(), S::kPaused);
  EXPECT_EQ(Fake()->Rates(), (std::vector<double>{0.0, 1.0, 0.0}));
}

TEST_F(RefusedStartTest, APlayAfterARefusalStartsAgainAndResolves) {
  ToReadyOnARefusingPort();
  StartPlayback();
  Refuse();
  Pull();
  play_results_.clear();
  StartPlayback();
  EXPECT_EQ(Pull(), (Names{"play", "playing"}));
  EXPECT_EQ(Fake()->Rates(), (std::vector<double>{0.0, 1.0, 0.0, 1.0}));
  PortState(PlayerState::kPresenting);
  EXPECT_EQ(Pull(), (Names{"play:ok"}));
  EXPECT_EQ(play_results_, (std::vector<PlayResultCode>{PlayResultCode::kOk}));
  EXPECT_FALSE(machine_->IsPaused());
  EXPECT_EQ(machine_->GetState(), S::kPlaying);
}

TEST_F(RefusedStartTest, EveryPendingPlayIsRejectedByOneRefusal) {
  ToReadyOnARefusingPort();
  StartPlayback();
  StartPlayback();
  EXPECT_EQ(Pull(), (Names{"play", "playing"}));
  Refuse();
  EXPECT_EQ(Pull(), (Names{"timeupdate", "pause", "play:not-allowed",
                           "play:not-allowed"}));
}

TEST_F(RefusedStartTest, APlayBeforeDataWaitsForThePortToPresent) {
  port_.SetMayRefuseStart(true);
  Create();
  Load();
  Open();
  StartPlayback();
  Pull();
  Preroll();
  EXPECT_EQ(Pull(),
            (Names{"loadeddata", "canplay", "playing", "canplaythrough"}));
  EXPECT_TRUE(play_results_.empty());
  PortState(PlayerState::kPresenting);
  EXPECT_EQ(Pull(), (Names{"play:ok"}));
}

TEST_F(RefusedStartTest, APlayBeforeDataIsRejectedWhenTheStartIsRefused) {
  port_.SetMayRefuseStart(true);
  Create();
  Load();
  Open();
  StartPlayback();
  Pull();
  Preroll();
  Pull();
  Refuse();
  EXPECT_EQ(Pull(), (Names{"timeupdate", "pause", "play:not-allowed"}));
  EXPECT_TRUE(machine_->IsPaused());
}

TEST_F(RefusedStartTest, APlayWhileThePortPresentsResolvesAtOnce) {
  ToReadyOnARefusingPort();
  StartPlayback();
  PortState(PlayerState::kPresenting);
  EXPECT_EQ(Pull(), (Names{"play", "playing", "play:ok"}));
  StartPlayback();
  EXPECT_EQ(Pull(), (Names{"play:ok"}));
}

TEST_F(RefusedStartTest, EveryStartFromZeroIsConfirmedAgain) {
  ToReadyOnARefusingPort();
  StartPlayback();
  PortState(PlayerState::kPresenting);
  Pause();
  PortState(PlayerState::kReady);
  Pull();
  play_results_.clear();
  StartPlayback();
  EXPECT_EQ(Pull(), (Names{"play", "playing"}));
  EXPECT_TRUE(play_results_.empty());
  Refuse();
  EXPECT_EQ(Pull(), (Names{"timeupdate", "pause", "play:not-allowed"}));
}

TEST_F(RefusedStartTest, APauseBeforeThePortAnswersAbortsAndIgnoresTheRefusal) {
  ToReadyOnARefusingPort();
  StartPlayback();
  Pull();
  Pause();
  EXPECT_EQ(Pull(), (Names{"timeupdate", "pause", "play:abort"}));
  Refuse();
  EXPECT_TRUE(Pull().empty());
  PortState(PlayerState::kPresenting);
  EXPECT_TRUE(Pull().empty());
  EXPECT_EQ(play_results_,
            (std::vector<PlayResultCode>{PlayResultCode::kAbort}));
}

TEST_F(RefusedStartTest, ReachingTheEndConfirmsTheStart) {
  ToReadyOnARefusingPort();
  StartPlayback();
  Pull();
  PortState(PlayerState::kEndOfStream);
  EXPECT_EQ(Pull(), (Names{"play:ok", "timeupdate", "pause", "ended"}));
  EXPECT_EQ(play_results_, (std::vector<PlayResultCode>{PlayResultCode::kOk}));
}

TEST_F(RefusedStartTest, ARefusedAutoplayPausesWithoutACompletion) {
  port_.SetMayRefuseStart(true);
  Create();
  Do([this] { machine_->SetAutoplay(true); });
  Load();
  Open();
  Preroll();
  Pull();
  EXPECT_FALSE(machine_->IsPaused());
  Refuse();
  EXPECT_EQ(Pull(), (Names{"timeupdate", "pause"}));
  EXPECT_TRUE(machine_->IsPaused());
  Feed(1);
  EXPECT_TRUE(machine_->IsPaused());
}

TEST_F(RefusedStartTest, ARecreatedPortConfirmsItsOwnStart) {
  ToReadyOnARefusingPort();
  StartPlayback();
  PortState(PlayerState::kPresenting);
  Pull();
  Do([this] {
    ASSERT_TRUE(
        Fake()
            ->ReportError({.status = absl::UnavailableError("lost"),
                           .category = penumbra::PortErrorCategory::kPlatform,
                           .recovery = penumbra::RecoveryHint::kRecreate})
            .ok());
  });
  Pull();
  play_results_.clear();
  StartPlayback();
  Pull();
  EXPECT_TRUE(play_results_.empty());
  Preroll();
  Pull();
  EXPECT_TRUE(play_results_.empty());
  PortState(PlayerState::kPresenting);
  Pull();
  EXPECT_EQ(play_results_, (std::vector<PlayResultCode>{PlayResultCode::kOk}));
}

TEST_F(RefusedStartTest, ARefusalAfterAResolvedPlayStillPauses) {
  ToPlaying();
  Refuse();
  EXPECT_EQ(Pull(), (Names{"timeupdate", "pause"}));
  EXPECT_TRUE(machine_->IsPaused());
  EXPECT_FALSE(machine_->GetError().has_value());
}

TEST_F(RefusedStartTest, ARefusalWhilePausedIsIgnored) {
  ToReadyOnARefusingPort();
  Refuse();
  EXPECT_TRUE(Pull().empty());
  EXPECT_EQ(machine_->GetState(), S::kReady);
}

TEST_F(RefusedStartTest, OtherTransientPermissionErrorsStayTelemetry) {
  ToReadyOnARefusingPort();
  StartPlayback();
  PortState(PlayerState::kPresenting);
  Pull();
  Do([this] {
    ASSERT_TRUE(
        Fake()
            ->ReportError({.status = absl::PermissionDeniedError("output"),
                           .category = penumbra::PortErrorCategory::kOutput,
                           .recovery = penumbra::RecoveryHint::kTransient})
            .ok());
  });
  EXPECT_TRUE(Pull().empty());
  EXPECT_FALSE(machine_->IsPaused());
}

void ReportRecreate(penumbra::test::FakePlayer* player) {
  ASSERT_TRUE(
      player
          ->ReportError({.status = absl::UnavailableError("lost"),
                         .category = penumbra::PortErrorCategory::kPlatform,
                         .recovery = penumbra::RecoveryHint::kRecreate})
          .ok());
}

TEST_F(MachineTest, APortPlayerGetsNoRecorderUnlessOneIsConfigured) {
  Create();
  Load();
  Open();
  ASSERT_NE(port_.LatestPlayer(), nullptr);
  EXPECT_EQ(port_.LatestPlayer()->Config().evidence, nullptr);
}

TEST_F(MachineTest, TheRecorderIsHandedToEveryPortPlayer) {
  const auto recorder = std::make_shared<CountingRecorder>();
  config_.evidence = recorder;
  ToPlaying();
  ASSERT_NE(port_.LatestPlayer(), nullptr);
  EXPECT_EQ(port_.LatestPlayer()->Config().evidence, recorder);
  Do([this] { ReportRecreate(Fake()); });
  ASSERT_EQ(port_.PlayersCreated(), 2);
  EXPECT_EQ(port_.LatestPlayer()->Config().evidence, recorder);
  EXPECT_EQ(recorder->Records(), 1);
}

TEST_F(MachineTest, EverySeekIsRecordedWithItsTicketModeTargetAndResolution) {
  const auto recorder = std::make_shared<CollectingRecorder>();
  config_.evidence = recorder;
  Create();
  Load();
  source_->keyframe_interval_ms = 1000;
  Open();
  Preroll();
  ASSERT_TRUE(recorder->Records().empty());
  Seek(2000);
  ASSERT_EQ(recorder->Records().size(), 1U);
  const penumbra::EvidenceRecord accurate = recorder->Records()[0];
  EXPECT_EQ(accurate.kind, penumbra::EvidenceKind::kSeek);
  EXPECT_EQ(accurate.detail,
            static_cast<uint8_t>(penumbra::EvidenceSeekMode::kAccurate));
  EXPECT_EQ(accurate.ticket, Fake()->Ticket());
  EXPECT_EQ(accurate.media_time_us, 2'000'000);
  EXPECT_EQ(accurate.value, 2'000'000);
  FastSeek(2600);
  ASSERT_EQ(recorder->Records().size(), 2U);
  const penumbra::EvidenceRecord fast = recorder->Records()[1];
  EXPECT_EQ(fast.detail,
            static_cast<uint8_t>(penumbra::EvidenceSeekMode::kFast));
  EXPECT_EQ(fast.ticket, accurate.ticket + 1);
  EXPECT_EQ(fast.ticket, Fake()->Ticket());
  EXPECT_EQ(fast.media_time_us, 2'600'000);
  EXPECT_EQ(fast.value, 2'000'000);
}

TEST_F(MachineTest, ARecreatedPortPlayerSeekIsRecordedWithANewTicket) {
  const auto recorder = std::make_shared<CollectingRecorder>();
  config_.evidence = recorder;
  ToPlaying();
  SetMediaTime(600);
  ASSERT_TRUE(recorder->Records().empty());
  Do([this] { ReportRecreate(Fake()); });
  ASSERT_EQ(recorder->Records().size(), 1U);
  EXPECT_EQ(recorder->Records()[0].kind, penumbra::EvidenceKind::kSeek);
  EXPECT_EQ(recorder->Records()[0].ticket, Fake()->Ticket());
  EXPECT_EQ(recorder->Records()[0].media_time_us, 600'000);
}

TEST_F(MachineTest, RecreateHintRebuildsThePlayerAndResumes) {
  ToPlaying();
  SetMediaTime(600);
  Do([this] { ReportRecreate(Fake()); });
  EXPECT_EQ(port_.PlayersCreated(), 2);
  EXPECT_EQ(port_.ActivePlayers(), 1);
  EXPECT_EQ(Pull(), (Names{"timeupdate", "waiting"}));
  EXPECT_EQ(machine_->GetState(), S::kBuffering);
  EXPECT_EQ(Fake()->Seeks(),
            (std::vector<MediaTime>{MediaTime::FromMilliseconds(600)}));
  EXPECT_TRUE(source_->seeks.empty());
  Preroll(1);
  EXPECT_EQ(Pull(), (Names{"canplay", "playing", "canplaythrough"}));
  EXPECT_EQ(machine_->GetState(), S::kPlaying);
  EXPECT_FALSE(machine_->GetError().has_value());
}

TEST_F(MachineTest, RecreateWhilePausedBuffersWithoutEvents) {
  ToPlaying();
  Pause();
  Pull();
  Do([this] { ReportRecreate(Fake()); });
  EXPECT_TRUE(Pull().empty());
  EXPECT_EQ(machine_->GetState(), S::kBuffering);
}

TEST_F(MachineTest, RecreateWhileReadyBuffers) {
  ToReady();
  Do([this] { ReportRecreate(Fake()); });
  EXPECT_EQ(machine_->GetState(), S::kBuffering);
}

TEST_F(MachineTest, RepeatedRecreationBecomesFatal) {
  config_.max_recreate_attempts = 1;
  ToPlaying();
  Do([this] { ReportRecreate(Fake()); });
  EXPECT_FALSE(machine_->GetError().has_value());
  Do([this] { ReportRecreate(Fake()); });
  ASSERT_TRUE(machine_->GetError().has_value());
  EXPECT_EQ(machine_->GetError()->detail.code,
            base::ErrorCode::kPlayerInternal);
  EXPECT_EQ(machine_->GetState(), S::kError);
  EXPECT_EQ(port_.ActivePlayers(), 0);
}

TEST_F(MachineTest, CapabilityRecreateExhaustionReportsCapabilityChanged) {
  config_.max_recreate_attempts = 1;
  ToPlaying();
  auto report = [this] {
    ASSERT_TRUE(
        Fake()
            ->ReportError({.status = absl::UnavailableError("route lost"),
                           .category = penumbra::PortErrorCategory::kCapability,
                           .recovery = penumbra::RecoveryHint::kRecreate})
            .ok());
  };
  Do(report);
  EXPECT_EQ(port_.PlayersCreated(), 2);
  EXPECT_FALSE(machine_->GetError().has_value());
  Do(report);
  ASSERT_TRUE(machine_->GetError().has_value());
  EXPECT_EQ(machine_->GetError()->detail.code,
            base::ErrorCode::kCapabilityChanged);
  EXPECT_EQ(machine_->GetError()->code, MediaErrorCode::kDecode);
  EXPECT_EQ(machine_->GetState(), S::kError);
  EXPECT_EQ(port_.ActivePlayers(), 0);
}

TEST_F(MachineTest, CapabilityFatalStillReportsCodecUnsupported) {
  ToReady();
  Do([this] {
    ASSERT_TRUE(
        Fake()
            ->ReportError({.status = absl::UnavailableError("capability"),
                           .category = penumbra::PortErrorCategory::kCapability,
                           .recovery = penumbra::RecoveryHint::kFatal})
            .ok());
  });
  ASSERT_TRUE(machine_->GetError().has_value());
  EXPECT_EQ(machine_->GetError()->detail.code,
            base::ErrorCode::kCodecUnsupported);
}

TEST_F(MachineTest, CapabilityTransientRemainsTelemetryOnly) {
  ToPlaying();
  Do([this] {
    ASSERT_TRUE(
        Fake()
            ->ReportError({.status = absl::UnavailableError("capability"),
                           .category = penumbra::PortErrorCategory::kCapability,
                           .recovery = penumbra::RecoveryHint::kTransient})
            .ok());
  });
  EXPECT_TRUE(Pull().empty());
  EXPECT_FALSE(machine_->GetError().has_value());
  EXPECT_EQ(machine_->GetState(), S::kPlaying);
}

TEST_F(MachineTest, CapabilityRecreateExhaustionKeepsAttachedDetail) {
  config_.max_recreate_attempts = 0;
  ToReady();
  const base::UrlRedactor redactor;
  const auto status = base::AttachErrorDetail(
      absl::PermissionDeniedError("license"),
      Detail(base::ErrorCode::kDrmLicenseDenied), redactor);
  Do([this, &status] {
    ASSERT_TRUE(
        Fake()
            ->ReportError({.status = status,
                           .category = penumbra::PortErrorCategory::kCapability,
                           .recovery = penumbra::RecoveryHint::kRecreate})
            .ok());
  });
  ASSERT_TRUE(machine_->GetError().has_value());
  EXPECT_EQ(machine_->GetError()->detail.code,
            base::ErrorCode::kDrmLicenseDenied);
}

TEST_F(MachineTest, CapabilityRecreateCreateFailureUsesCreateFailureDetail) {
  ToPlaying();
  port_.FailNextCreate(absl::UnavailableError("no decoder"));
  Do([this] {
    ASSERT_TRUE(
        Fake()
            ->ReportError({.status = absl::UnavailableError("route lost"),
                           .category = penumbra::PortErrorCategory::kCapability,
                           .recovery = penumbra::RecoveryHint::kRecreate})
            .ok());
  });
  ASSERT_TRUE(machine_->GetError().has_value());
  EXPECT_EQ(machine_->GetError()->detail.code,
            base::ErrorCode::kDecoderInitializationFailed);
}

TEST_F(MachineTest, PresentingAloneDoesNotRefillTheRecreationBudget) {
  config_.max_recreate_attempts = 1;
  ToPlaying();
  SetMediaTime(600);
  Do([this] { ReportRecreate(Fake()); });
  Preroll(1);
  PortState(PlayerState::kPresenting);
  SetMediaTime(680);
  Do([this] { ReportRecreate(Fake()); });
  ASSERT_TRUE(machine_->GetError().has_value());
  EXPECT_EQ(machine_->GetState(), S::kError);
  EXPECT_EQ(port_.PlayersCreated(), 2);
}

TEST_F(MachineTest, AFaultThatRecursAtOnePositionEndsInOneError) {
  ToPlaying();
  SetMediaTime(600);
  Pull();
  for (int attempt = 0; attempt < 2; ++attempt) {
    Do([this] { ReportRecreate(Fake()); });
    ASSERT_FALSE(machine_->GetError().has_value()) << attempt;
    Preroll(1);
    PortState(PlayerState::kPresenting);
    SetMediaTime(600 + (80 * (attempt + 1)));
  }
  Do([this] { ReportRecreate(Fake()); });
  ASSERT_TRUE(machine_->GetError().has_value());
  EXPECT_EQ(port_.PlayersCreated(), 3);
  const Names events = Pull();
  EXPECT_EQ(std::ranges::count(events, "error"), 1);
}

TEST_F(MachineTest, ProgressRefillsTheRecreationBudget) {
  config_.max_recreate_attempts = 1;
  ToPlaying();
  SetMediaTime(600);
  Do([this] { ReportRecreate(Fake()); });
  Preroll(1);
  PortState(PlayerState::kPresenting);
  SetMediaTime(1600);
  Do([this] { ReportRecreate(Fake()); });
  EXPECT_FALSE(machine_->GetError().has_value());
  EXPECT_EQ(port_.PlayersCreated(), 3);
}

TEST_F(MachineTest, AFaultElsewhereAfterASeekBackHasAFreshBudget) {
  config_.max_recreate_attempts = 1;
  ToPlaying();
  SetMediaTime(2500);
  Do([this] { ReportRecreate(Fake()); });
  Preroll(1);
  PortState(PlayerState::kPresenting);
  SetMediaTime(1000);
  Do([this] { ReportRecreate(Fake()); });
  EXPECT_FALSE(machine_->GetError().has_value());
}

TEST_F(MachineTest, ProgressShortOfTheConfiguredDistanceDoesNotRefill) {
  config_.max_recreate_attempts = 1;
  config_.recreate_progress_ms = 2000;
  ToPlaying();
  SetMediaTime(600);
  Do([this] { ReportRecreate(Fake()); });
  Preroll(1);
  PortState(PlayerState::kPresenting);
  SetMediaTime(2500);
  Do([this] { ReportRecreate(Fake()); });
  EXPECT_TRUE(machine_->GetError().has_value());
}

TEST_F(MachineTest, FailedRecreationIsFatal) {
  ToPlaying();
  port_.FailNextCreate(absl::UnavailableError("no decoder"));
  Do([this] { ReportRecreate(Fake()); });
  ASSERT_TRUE(machine_->GetError().has_value());
  EXPECT_EQ(machine_->GetError()->detail.code,
            base::ErrorCode::kDecoderInitializationFailed);
}

TEST_F(MachineTest, PortSeekFailureRecreatesTheInstance) {
  ToReady();
  Fake()->FailNextSeek(absl::UnavailableError("seek"));
  Seek(500);
  EXPECT_EQ(port_.PlayersCreated(), 2);
  EXPECT_FALSE(machine_->GetError().has_value());
  EXPECT_EQ(Fake()->Seeks(),
            (std::vector<MediaTime>{MediaTime::FromMilliseconds(500)}));
  EXPECT_TRUE(machine_->IsSeeking());
}

TEST_F(MachineTest, FatalSourceErrorAfterMetadata) {
  ToPlaying();
  Do([this] {
    source_->sink->OnSourceError(
        Detail(base::ErrorCode::kNetworkRequestFailed));
  });
  EXPECT_EQ(Pull(), (Names{"error"}));
  EXPECT_EQ(machine_->GetError()->code, MediaErrorCode::kNetwork);
  EXPECT_EQ(machine_->GetNetworkState(), NetworkState::kIdle);
}

TEST_F(MachineTest, NonFatalSourceErrorsDoNotStopPlayback) {
  ToPlaying();
  Do([this] {
    source_->sink->OnSourceError(Detail(base::ErrorCode::kNetworkTimeout));
  });
  EXPECT_TRUE(Pull().empty());
  EXPECT_EQ(machine_->GetState(), S::kPlaying);
}

TEST_F(MachineTest, SeekAfterFatalErrorIsRejected) {
  Reach(S::kError);
  Do([this] {
    EXPECT_EQ(machine_->Seek(MediaTime::Zero()).code(),
              absl::StatusCode::kFailedPrecondition);
  });
}

TEST_F(MachineTest, LoadWhilePendingResetsAndRejectsPlays) {
  Create();
  Load();
  Open();
  StartPlayback();
  Load();
  EXPECT_EQ(Pull(), (Names{"play:abort", "abort", "emptied", "loadstart"}));
  EXPECT_EQ(machine_->GetReadyState(), ReadyState::kHaveNothing);
  EXPECT_TRUE(machine_->IsPaused());
  EXPECT_EQ(machine_->GetState(), S::kLoading);
  EXPECT_EQ(port_.ActivePlayers(), 0);
}

TEST_F(MachineTest, LoadFromPlayingFiresAbortEmptiedTimeUpdate) {
  ToPlaying();
  SetMediaTime(600);
  Do([this] { machine_->Play([](const PlayResult&) {}); });
  Pull();
  Do([this] {
    EXPECT_EQ(machine_->CurrentTime(), MediaTime::FromMilliseconds(600));
  });
  auto old_source = source_;
  Load();
  EXPECT_EQ(Pull(), (Names{"abort", "emptied", "timeupdate", "loadstart"}));
  EXPECT_TRUE(old_source->closed);
  EXPECT_EQ(machine_->GetDuration(), MediaTime::Unknown());
  EXPECT_TRUE(PulledEvent("emptied").state.paused);
  EXPECT_EQ(PulledEvent("emptied").state.network, NetworkState::kEmpty);
}

TEST_F(MachineTest, LoadClearsTheError) {
  Reach(S::kError);
  Pull();
  Load();
  EXPECT_FALSE(machine_->GetError().has_value());
  EXPECT_EQ(machine_->GetState(), S::kLoading);
}

TEST_F(MachineTest, LoadingNothingEmptiesTheElement) {
  ToReady();
  Do([this] { machine_->Load(nullptr); });
  EXPECT_EQ(Pull(), (Names{"abort", "emptied"}));
  EXPECT_EQ(machine_->GetNetworkState(), NetworkState::kEmpty);
  EXPECT_EQ(machine_->GetState(), S::kIdle);
}

TEST_F(MachineTest, LoadDropsUndeliveredEvents) {
  Create();
  Load();
  Open();
  Load();
  EXPECT_EQ(Pull(), (Names{"abort", "emptied", "loadstart"}));
}

TEST_F(MachineTest, OldSourceCallbacksAreIgnoredAfterReload) {
  Create();
  Load();
  auto old_source = source_;
  Load();
  Pull();
  Do([&old_source] { old_source->CompleteOpen(); });
  EXPECT_TRUE(Pull().empty());
  EXPECT_EQ(machine_->GetReadyState(), ReadyState::kHaveNothing);
  EXPECT_EQ(port_.PlayersCreated(), 0);
}

TEST_F(MachineTest, LoadFromEveryStateResetsToIdleThenLoading) {
  for (const S state : kAllPlaybackStates) {
    Destroy();
    Reach(state);
    Load();
    EXPECT_EQ(machine_->GetState(), S::kLoading) << PlaybackStateName(state);
    EXPECT_EQ(machine_->GetReadyState(), ReadyState::kHaveNothing);
    EXPECT_FALSE(machine_->GetError().has_value());
  }
  for (const S state : kAllPlaybackStates) {
    if (state != S::kIdle) {
      EXPECT_TRUE(edges_.contains({state, S::kIdle}))
          << PlaybackStateName(state);
    }
  }
}

TEST_F(MachineTest, EveryLegalTransitionIsExercised) {
  const auto fail = [this] {
    Do([this] {
      source_->sink->OnSourceError(
          Detail(base::ErrorCode::kNetworkRequestFailed));
    });
  };
  const auto recreate = [this] { Do([this] { ReportRecreate(Fake()); }); };
  const auto feed_more = [this] {
    Grant(kVideoTrack);
    Grant(kAudioTrack);
  };

  Create();
  Load();
  Open();
  source_->Hold();
  Seek(2000);
  DeliverBatch(kVideoTrack, 1);
  DeliverBatch(kAudioTrack, 1);
  PortState(PlayerState::kReady);
  fail();

  Reach(S::kReady);
  source_->Hold();
  Seek(2500);
  DeliverBatch(kVideoTrack, 1);
  DeliverBatch(kAudioTrack, 1);
  PortState(PlayerState::kReady);
  feed_more();
  Seek(100);
  DeliverAndReady();
  StartPlayback();
  Seek(2000);
  DeliverAndReady();
  Pause();
  Seek(150);
  DeliverAndReady();
  PortState(PlayerState::kEndOfStream);
  Seek(0);
  DeliverAndReady();
  fail();

  Create();
  Load();
  Open();
  StartPlayback();
  Preroll(1);
  Pause();
  recreate();
  StartPlayback();
  fail();

  Reach(S::kReady);
  PortState(PlayerState::kEndOfStream);
  fail();

  Reach(S::kPaused);
  PortState(PlayerState::kEndOfStream);
  Seek(0);

  Reach(S::kPlaying);
  Seek(100);
  fail();

  Reach(S::kPlaying);
  fail();

  Reach(S::kReady);
  fail();

  Reach(S::kPrerolling);
  fail();

  Reach(S::kPaused);
  fail();

  Reach(S::kBuffering);
  Seek(100);

  Reach(S::kBuffering);
  Do([this] { source_->Release(); });
  PortState(PlayerState::kReady);

  Reach(S::kBuffering);
  Pause();
  Do([this] { source_->Release(); });
  PortState(PlayerState::kReady);

  Reach(S::kBuffering);
  PortState(PlayerState::kEndOfStream);
  fail();

  Reach(S::kBuffering);
  fail();

  Reach(S::kReady);
  recreate();

  Reach(S::kEnded);
  fail();

  Reach(S::kError);

  std::set<std::pair<S, S>> legal;
  for (const S from : kAllPlaybackStates) {
    for (const S to : kAllPlaybackStates) {
      if (IsLegalTransition(from, to) && to != S::kIdle) {
        legal.insert({from, to});
      }
    }
  }
  for (const auto& edge : legal) {
    EXPECT_TRUE(edges_.contains(edge))
        << PlaybackStateName(edge.first) << " -> "
        << PlaybackStateName(edge.second);
  }
  for (const auto& edge : edges_) {
    EXPECT_TRUE(IsLegalTransition(edge.first, edge.second));
  }
}

TEST_F(MachineTest, DestroyingInEveryStateReleasesEverything) {
  for (const S state : kAllPlaybackStates) {
    Destroy();
    Reach(state);
    auto sentinel = std::make_shared<int>(0);
    const std::weak_ptr<int> weak = sentinel;
    Do([this, sentinel = std::move(sentinel)]() mutable {
      machine_->Play([sentinel](const PlayResult&) {});
      sentinel.reset();
    });
    Do([this] { machine_.reset(); });
    EXPECT_TRUE(weak.expired()) << PlaybackStateName(state);
    EXPECT_EQ(port_.ActivePlayers(), 0) << PlaybackStateName(state);
    if (source_ != nullptr && state != S::kIdle) {
      EXPECT_TRUE(source_->closed) << PlaybackStateName(state);
    }
    env_.RunUntilIdle();
  }
}

TEST_F(MachineTest, EventsAfterShutdownAreDropped) {
  ToPlaying();
  Do([this] { machine_->Shutdown(); });
  EXPECT_EQ(port_.ActivePlayers(), 0);
  Do([this] {
    machine_->Play([](const PlayResult&) {});
    machine_->Pause();
    EXPECT_EQ(machine_->Seek(MediaTime::Zero()).code(),
              absl::StatusCode::kFailedPrecondition);
  });
  EXPECT_TRUE(machine_->Events().empty());
}

TEST_F(MachineTest, StopFailureKeepsThePlayerUntilQuiescent) {
  ToPlaying();
  auto* player = Fake();
  player->FailNextStops(2);
  Do([this] { machine_.reset(); });
  EXPECT_EQ(port_.ActivePlayers(), 1);
  EXPECT_FALSE(player->IsStopped());
  env_.FastForwardBy(absl::Milliseconds(10));
  EXPECT_EQ(port_.ActivePlayers(), 1);
  env_.FastForwardBy(absl::Milliseconds(10));
  EXPECT_EQ(port_.ActivePlayers(), 0);
}

TEST_F(MachineTest, PortEventsAfterDestructionAreNoOps) {
  ToPlaying();
  auto* player = Fake();
  player->FailNextStops(1);
  Do([this] { machine_.reset(); });
  Do([player] {
    EXPECT_TRUE(player->EmitState(PlayerState::kReady).ok());
    EXPECT_TRUE(player->RequestData(kVideoTrack, 1).ok());
  });
  env_.FastForwardBy(absl::Milliseconds(20));
  EXPECT_EQ(port_.ActivePlayers(), 0);
}

TEST_F(MachineTest, PlaybackRateIsValidatedAndAppliedWhilePlaying) {
  ToPlaying();
  Do([this] {
    EXPECT_EQ(machine_->SetPlaybackRate(-1).code(),
              absl::StatusCode::kInvalidArgument);
    EXPECT_EQ(machine_->SetPlaybackRate(std::nan("")).code(),
              absl::StatusCode::kInvalidArgument);
    EXPECT_TRUE(machine_->SetPlaybackRate(2.0).ok());
    EXPECT_TRUE(machine_->SetPlaybackRate(2.0).ok());
  });
  EXPECT_EQ(Pull(), (Names{"ratechange"}));
  EXPECT_EQ(Fake()->Rates(), (std::vector<double>{0.0, 1.0, 2.0}));
  EXPECT_EQ(machine_->GetPlaybackRate(), 2.0);
}

TEST_F(MachineTest, PlaybackRateWhilePausedWaitsForPlay) {
  ToReady();
  Do([this] { EXPECT_TRUE(machine_->SetPlaybackRate(0.5).ok()); });
  EXPECT_EQ(Fake()->Rates(), (std::vector<double>{0.0}));
  StartPlayback();
  EXPECT_EQ(Fake()->Rates(), (std::vector<double>{0.0, 0.5}));
}

TEST_F(MachineTest, PreservesPitchChangesReachTheActivePort) {
  ToReady();
  Do([this] { EXPECT_TRUE(machine_->SetPreservesPitch(false).ok()); });
  EXPECT_FALSE(Fake()->PreservesPitch());
  Do([this] { EXPECT_TRUE(machine_->SetPreservesPitch(true).ok()); });
  EXPECT_TRUE(Fake()->PreservesPitch());
}

TEST_F(MachineTest, NonFiniteRatesAreRejected) {
  ToPlaying();
  Do([this] {
    EXPECT_EQ(machine_->SetPlaybackRate(std::numeric_limits<double>::infinity())
                  .code(),
              absl::StatusCode::kInvalidArgument);
    EXPECT_EQ(machine_->GetPlaybackRate(), 1.0);
  });
}

TEST_F(MachineTest, DefaultPlaybackRateAppliesAtLoad) {
  Create();
  Do([this] {
    EXPECT_TRUE(machine_->SetDefaultPlaybackRate(1.5).ok());
    EXPECT_TRUE(machine_->SetPlaybackRate(3.0).ok());
  });
  EXPECT_EQ(Pull(), (Names{"ratechange", "ratechange"}));
  Load();
  EXPECT_EQ(Pull(), (Names{"ratechange", "loadstart"}));
  EXPECT_EQ(machine_->GetPlaybackRate(), 1.5);
}

TEST_F(MachineTest, VolumeAndMutedReachThePort) {
  ToReady();
  Do([this] {
    EXPECT_EQ(machine_->SetVolume(2.0).code(),
              absl::StatusCode::kInvalidArgument);
    EXPECT_TRUE(machine_->SetVolume(0.5).ok());
    EXPECT_TRUE(machine_->SetMuted(true).ok());
    EXPECT_TRUE(machine_->SetMuted(true).ok());
    EXPECT_TRUE(machine_->SetMuted(false).ok());
  });
  EXPECT_EQ(Pull(), (Names{"volumechange", "volumechange", "volumechange"}));
  EXPECT_EQ(Fake()->Volumes(), (std::vector<double>{1.0, 0.5, 0.0, 0.5}));
}

TEST_F(MachineTest, VolumeSetBeforeLoadIsAppliedToTheNewPlayer) {
  Create();
  Do([this] {
    EXPECT_TRUE(machine_->SetVolume(0.25).ok());
    EXPECT_TRUE(machine_->SetMuted(true).ok());
  });
  Load();
  Open();
  EXPECT_EQ(Fake()->Volumes(), (std::vector<double>{0.0}));
}

TEST_F(MachineTest, DurationChangesFireAndClampTheEnd) {
  ToReady();
  Do([this] { source_->sink->OnDurationChanged(MediaTime::FromSeconds(2)); });
  EXPECT_EQ(Pull(), (Names{"durationchange"}));
  EXPECT_EQ(machine_->GetDuration(), MediaTime::FromSeconds(2));
  Do([this] { source_->sink->OnDurationChanged(MediaTime::Infinite()); });
  EXPECT_EQ(Pull(), (Names{"durationchange"}));
  Seek(5000);
  EXPECT_EQ(Fake()->Seeks().back(), MediaTime::FromSeconds(5));
}

TEST_F(MachineTest, ShrinkingDurationBelowThePositionSeeksToTheEnd) {
  ToReady();
  Seek(1500);
  Preroll(1);
  Pull();
  Do([this] { source_->sink->OnDurationChanged(MediaTime::FromSeconds(1)); });
  EXPECT_EQ(Pull(), (Names{"durationchange", "seeking"}));
  EXPECT_EQ(Fake()->Seeks().back(), MediaTime::FromSeconds(1));
}

TEST_F(MachineTest, DroppedFramesAreReportedAsTheyAccumulate) {
  std::vector<uint64_t> reported;
  config_.on_frames_dropped = [&reported](uint64_t count) {
    reported.push_back(count);
  };
  ToPlaying();
  env_.FastForwardBy(absl::Milliseconds(config_.timeupdate_interval_ms));
  EXPECT_TRUE(reported.empty());
  Fake()->SetDroppedFrames(3);
  env_.FastForwardBy(absl::Milliseconds(config_.timeupdate_interval_ms));
  EXPECT_EQ(reported, (std::vector<uint64_t>{3}));
  env_.FastForwardBy(absl::Milliseconds(config_.timeupdate_interval_ms));
  EXPECT_EQ(reported, (std::vector<uint64_t>{3}));
  Fake()->SetDroppedFrames(5);
  env_.FastForwardBy(absl::Milliseconds(config_.timeupdate_interval_ms));
  EXPECT_EQ(reported, (std::vector<uint64_t>{3, 2}));
}

TEST_F(MachineTest, DroppedFramesAreNotLostOrRepeatedAcrossASeek) {
  std::vector<uint64_t> reported;
  config_.on_frames_dropped = [&reported](uint64_t count) {
    reported.push_back(count);
  };
  ToPlaying();
  Fake()->SetDroppedFrames(4);
  Seek(1000);
  EXPECT_EQ(reported, (std::vector<uint64_t>{4}));
  Preroll(1);
  env_.FastForwardBy(absl::Milliseconds(config_.timeupdate_interval_ms));
  EXPECT_EQ(reported, (std::vector<uint64_t>{4}));
  Fake()->SetDroppedFrames(2);
  env_.FastForwardBy(absl::Milliseconds(config_.timeupdate_interval_ms));
  EXPECT_EQ(reported, (std::vector<uint64_t>{4, 2}));
}

TEST_F(MachineTest, DroppedFramesAreReportedBeforeALoadReplacesThePort) {
  std::vector<uint64_t> reported;
  config_.on_frames_dropped = [&reported](uint64_t count) {
    reported.push_back(count);
  };
  ToPlaying();
  Fake()->SetDroppedFrames(6);
  Load();
  EXPECT_EQ(reported, (std::vector<uint64_t>{6}));
}

TEST_F(MachineTest, QueueNotifiesWhenFirstEventArrives) {
  Create();
  int notifications = 0;
  machine_->Events().SetNotifyHook([&notifications] { ++notifications; });
  Load();
  EXPECT_EQ(notifications, 1);
  Open();
  EXPECT_EQ(notifications, 1);
  Pull();
  Pause();
  Do([this] { machine_->Play([](const PlayResult&) {}); });
  EXPECT_EQ(notifications, 2);
}

TEST_F(MachineTest, AdaptationLimitsCarryThePortOutputConditions) {
  ToBuffered();
  const auto sink = source_->sink;
  const auto ticket = source_->seek_ticket;
  Do([&] {
    const auto limits = sink->AdaptationLimitsFor(ticket);
    ASSERT_TRUE(limits.has_value());
    EXPECT_EQ(*limits, AdaptationLimits{});
    Fake()->SetOutputConditions(
        {.display_width = 1280, .display_height = 720, .overload_height = 0});
    const auto sized = sink->AdaptationLimitsFor(ticket);
    ASSERT_TRUE(sized.has_value());
    EXPECT_TRUE(sized->automatic);
    EXPECT_TRUE(sized->cap_to_display);
    EXPECT_EQ(sized->output,
              (penumbra::OutputConditions{.display_width = 1280,
                                          .display_height = 720,
                                          .overload_height = 0}));
    EXPECT_FALSE(sink->AdaptationLimitsFor(ticket + 1).has_value());
  });
}

TEST_F(MachineTest, MemoryPressureCapsTheAdaptationLimits) {
  ToBuffered();
  const auto sink = source_->sink;
  const auto ticket = source_->seek_ticket;
  const auto memory_cap = [&] {
    std::int32_t height = -1;
    Do([&] {
      const auto limits = sink->AdaptationLimitsFor(ticket);
      ASSERT_TRUE(limits.has_value());
      height = limits->memory_max_height;
    });
    return height;
  };
  EXPECT_EQ(memory_cap(), 0);
  EXPECT_TRUE(
      port_.SignalMemoryPressure(penumbra::MemoryPressure::kModerate).ok());
  env_.RunUntilIdle();
  EXPECT_EQ(memory_cap(), 720);
  EXPECT_TRUE(
      port_.SignalMemoryPressure(penumbra::MemoryPressure::kCritical).ok());
  env_.RunUntilIdle();
  EXPECT_EQ(memory_cap(), 480);
  EXPECT_TRUE(
      port_.SignalMemoryPressure(penumbra::MemoryPressure::kNormal).ok());
  env_.RunUntilIdle();
  EXPECT_EQ(memory_cap(), 0);
}

TEST_F(MachineTest, LowMemoryProfileCapsTheAdaptationLimits) {
  config_.memory_profile_mode = MemoryProfileMode::kAuto;
  config_.memory_profile_signals.low_ram_device = true;
  config_.low_memory_max_video_height = 720;
  ToBuffered();
  const auto sink = source_->sink;
  const auto ticket = source_->seek_ticket;
  Do([&] {
    const auto limits = sink->AdaptationLimitsFor(ticket);
    ASSERT_TRUE(limits.has_value());
    EXPECT_EQ(limits->memory_max_height, 720);
  });
  EXPECT_TRUE(
      port_.SignalMemoryPressure(penumbra::MemoryPressure::kCritical).ok());
  env_.RunUntilIdle();
  Do([&] {
    const auto limits = sink->AdaptationLimitsFor(ticket);
    ASSERT_TRUE(limits.has_value());
    EXPECT_EQ(limits->memory_max_height, 480);
  });
}

TEST_F(MachineTest, AdaptationLimitsKeepTheLastKnownDisplay) {
  ToBuffered();
  const auto sink = source_->sink;
  const auto ticket = source_->seek_ticket;
  Do([&] {
    Fake()->SetOutputConditions(
        {.display_width = 1920, .display_height = 1080, .overload_height = 0});
    ASSERT_TRUE(sink->AdaptationLimitsFor(ticket).has_value());
    Fake()->SetOutputConditions({});
    const auto hidden = sink->AdaptationLimitsFor(ticket);
    ASSERT_TRUE(hidden.has_value());
    EXPECT_EQ(hidden->output.display_width, 1920);
    EXPECT_EQ(hidden->output.display_height, 1080);
    Fake()->SetOutputConditions(
        {.display_width = 640, .display_height = 360, .overload_height = 0});
    const auto resized = sink->AdaptationLimitsFor(ticket);
    ASSERT_TRUE(resized.has_value());
    EXPECT_EQ(resized->output.display_width, 640);
    EXPECT_EQ(resized->output.display_height, 360);
  });
}

TEST_F(MachineTest, AnOverloadSurvivesARecreatedPlayer) {
  ToBuffered();
  const auto sink = source_->sink;
  const auto ticket = source_->seek_ticket;
  SetMediaTime(400);
  Do([&] {
    Fake()->SetOutputConditions({.display_width = 1280,
                                 .display_height = 720,
                                 .overload_height = 1080});
  });
  Do([this] { ReportRecreate(Fake()); });
  ASSERT_EQ(port_.PlayersCreated(), 2);
  Do([&] {
    const auto limits = sink->AdaptationLimitsFor(ticket);
    ASSERT_TRUE(limits.has_value());
    EXPECT_EQ(limits->output,
              (penumbra::OutputConditions{.display_width = 1280,
                                          .display_height = 720,
                                          .overload_height = 1080}));
    Fake()->SetOutputConditions({.display_width = 1280,
                                 .display_height = 720,
                                 .overload_height = 2160});
    const auto higher = sink->AdaptationLimitsFor(ticket);
    ASSERT_TRUE(higher.has_value());
    EXPECT_EQ(higher->output.overload_height, 1080);
    Fake()->SetOutputConditions(
        {.display_width = 1280, .display_height = 720, .overload_height = 720});
    const auto lower = sink->AdaptationLimitsFor(ticket);
    ASSERT_TRUE(lower.has_value());
    EXPECT_EQ(lower->output.overload_height, 720);
  });
}

TEST_F(MachineTest, AnOverloadSeenOnlyByTheTimeUpdateSurvivesARecreation) {
  ToPlaying();
  const auto sink = source_->sink;
  const auto ticket = source_->seek_ticket;
  Do([&] {
    Fake()->SetOutputConditions(
        {.display_width = 0, .display_height = 0, .overload_height = 1080});
  });
  Pause();
  Do([this] { ReportRecreate(Fake()); });
  ASSERT_EQ(port_.PlayersCreated(), 2);
  Do([&] {
    const auto limits = sink->AdaptationLimitsFor(ticket);
    ASSERT_TRUE(limits.has_value());
    EXPECT_EQ(limits->output.overload_height, 1080);
  });
}

TEST_F(MachineTest, ANewLoadForgetsTheOutputConditions) {
  ToBuffered();
  const auto first_sink = source_->sink;
  const auto first_ticket = source_->seek_ticket;
  Do([&] {
    Fake()->SetOutputConditions({.display_width = 1280,
                                 .display_height = 720,
                                 .overload_height = 1080});
    ASSERT_TRUE(first_sink->AdaptationLimitsFor(first_ticket).has_value());
  });
  Load();
  Open();
  const auto sink = source_->sink;
  const auto ticket = Fake()->Ticket();
  Do([&] {
    EXPECT_FALSE(first_sink->AdaptationLimitsFor(first_ticket).has_value());
    const auto limits = sink->AdaptationLimitsFor(ticket);
    ASSERT_TRUE(limits.has_value());
    EXPECT_EQ(limits->output, penumbra::OutputConditions{});
  });
}

TEST_F(MachineTest, OutputConditionsAreReportedWhenTheyChange) {
  std::vector<observability::MetricsEvent> events;
  config_.on_metric = [&](const observability::MetricsEvent& event) {
    events.push_back(event);
  };
  ToBuffered();
  const auto sink = source_->sink;
  const auto ticket = source_->seek_ticket;
  events.clear();
  Do([&] {
    Fake()->SetOutputConditions(
        {.display_width = 1280, .display_height = 720, .overload_height = 0});
    ASSERT_TRUE(sink->AdaptationLimitsFor(ticket).has_value());
    ASSERT_TRUE(sink->AdaptationLimitsFor(ticket).has_value());
  });
  ASSERT_EQ(events.size(), 1U);
  const auto* update =
      std::get_if<observability::OutputConditionsUpdate>(&events.front());
  ASSERT_NE(update, nullptr);
  EXPECT_EQ(update->display_width, 1280);
  EXPECT_EQ(update->display_height, 720);
  EXPECT_EQ(update->overload_height, 0);
  Do([&] {
    Fake()->SetOutputConditions(
        {.display_width = 1280, .display_height = 720, .overload_height = 540});
    ASSERT_TRUE(sink->AdaptationLimitsFor(ticket).has_value());
  });
  ASSERT_EQ(events.size(), 2U);
  update = std::get_if<observability::OutputConditionsUpdate>(&events.back());
  ASSERT_NE(update, nullptr);
  EXPECT_EQ(update->overload_height, 540);
}

TEST_F(MachineTest, ARenditionCapIsReportedOnceUntilItChanges) {
  std::vector<observability::RenditionCapUpdate> caps;
  config_.on_metric = [&](const observability::MetricsEvent& event) {
    if (const auto* cap =
            std::get_if<observability::RenditionCapUpdate>(&event)) {
      caps.push_back(*cap);
    }
  };
  ToBuffered();
  const auto sink = source_->sink;
  const auto ticket = source_->seek_ticket;
  const RenditionCap display{.height = 720,
                             .reason = player::RenditionCapReason::kDisplay};
  Do([&] {
    sink->OnRenditionCap(ticket, std::nullopt);
    sink->OnRenditionCap(ticket, display);
    sink->OnRenditionCap(ticket, display);
  });
  ASSERT_EQ(caps.size(), 1U);
  EXPECT_EQ(caps.front().cap_height, 720);
  EXPECT_EQ(caps.front().reason, player::RenditionCapReason::kDisplay);
  Do([&] {
    sink->OnRenditionCap(
        ticket, RenditionCap{.height = 360,
                             .reason = player::RenditionCapReason::kDecode});
    sink->OnRenditionCap(ticket, std::nullopt);
  });
  ASSERT_EQ(caps.size(), 3U);
  EXPECT_EQ(caps[1].cap_height, 360);
  EXPECT_EQ(caps[1].reason, player::RenditionCapReason::kDecode);
  EXPECT_EQ(caps[2].cap_height, 0);
}

TEST_F(MachineTest, AStaleRenditionCapIsIgnored) {
  std::vector<observability::RenditionCapUpdate> caps;
  config_.on_metric = [&](const observability::MetricsEvent& event) {
    if (const auto* cap =
            std::get_if<observability::RenditionCapUpdate>(&event)) {
      caps.push_back(*cap);
    }
  };
  ToBuffered();
  const auto sink = source_->sink;
  const auto ticket = source_->seek_ticket;
  Do([&] {
    sink->OnRenditionCap(
        ticket + 1,
        RenditionCap{.height = 720,
                     .reason = player::RenditionCapReason::kDisplay});
  });
  EXPECT_TRUE(caps.empty());
}

TEST_F(MachineTest, ANewLoadClearsTheReportedLimits) {
  std::vector<observability::MetricsEvent> events;
  config_.on_metric = [&](const observability::MetricsEvent& event) {
    events.push_back(event);
  };
  ToBuffered();
  const auto sink = source_->sink;
  const auto ticket = source_->seek_ticket;
  Do([&] {
    Fake()->SetOutputConditions(
        {.display_width = 1280, .display_height = 720, .overload_height = 0});
    ASSERT_TRUE(sink->AdaptationLimitsFor(ticket).has_value());
    sink->OnRenditionCap(
        ticket, RenditionCap{.height = 720,
                             .reason = player::RenditionCapReason::kDisplay});
  });
  events.clear();
  Load();
  Open();
  bool cleared_output = false;
  bool cleared_cap = false;
  for (const observability::MetricsEvent& event : events) {
    if (const auto* output =
            std::get_if<observability::OutputConditionsUpdate>(&event)) {
      cleared_output =
          output->display_width == 0 && output->overload_height == 0;
    }
    if (const auto* cap =
            std::get_if<observability::RenditionCapUpdate>(&event)) {
      cleared_cap = cap->cap_height == 0;
    }
  }
  EXPECT_TRUE(cleared_output);
  EXPECT_TRUE(cleared_cap);
}

TEST_F(MachineTest, AdaptationLimitsTakeThePreferencesFromTheHook) {
  bool automatic = false;
  bool cap_to_display = false;
  config_.adaptation_limits = [&] {
    return AdaptationLimits{
        .automatic = automatic,
        .cap_to_display = cap_to_display,
        .output = {
            .display_width = 1, .display_height = 1, .overload_height = 1}};
  };
  ToBuffered();
  const auto sink = source_->sink;
  const auto ticket = source_->seek_ticket;
  Do([&] {
    Fake()->SetOutputConditions(
        {.display_width = 1280, .display_height = 720, .overload_height = 0});
    const auto limits = sink->AdaptationLimitsFor(ticket);
    ASSERT_TRUE(limits.has_value());
    EXPECT_FALSE(limits->automatic);
    EXPECT_FALSE(limits->cap_to_display);
    EXPECT_EQ(limits->output,
              (penumbra::OutputConditions{.display_width = 1280,
                                          .display_height = 720,
                                          .overload_height = 0}));
    automatic = true;
    cap_to_display = true;
    const auto changed = sink->AdaptationLimitsFor(ticket);
    ASSERT_TRUE(changed.has_value());
    EXPECT_TRUE(changed->automatic);
    EXPECT_TRUE(changed->cap_to_display);
  });
}

TEST_F(MachineTest, StartupAdaptationLimitsNeedNoTicket) {
  Create();
  Load();
  const auto sink = source_->sink;
  ASSERT_NE(sink, nullptr);
  Do([&] {
    const auto before = sink->StartupAdaptationLimits();
    ASSERT_TRUE(before.has_value());
    EXPECT_EQ(*before, AdaptationLimits{});
  });
  Open();
  Do([&] {
    Fake()->SetOutputConditions(
        {.display_width = 640, .display_height = 360, .overload_height = 0});
    const auto sized = sink->StartupAdaptationLimits();
    ASSERT_TRUE(sized.has_value());
    EXPECT_TRUE(sized->cap_to_display);
    EXPECT_EQ(sized->output,
              (penumbra::OutputConditions{.display_width = 640,
                                          .display_height = 360,
                                          .overload_height = 0}));
  });
  Do([this] { machine_->Shutdown(); });
  Do([&] { EXPECT_FALSE(sink->StartupAdaptationLimits().has_value()); });
}

TEST_F(MachineTest, AdaptationLimitsAreWithheldAfterShutdown) {
  ToBuffered();
  const auto sink = source_->sink;
  const auto ticket = source_->seek_ticket;
  Do([this] { machine_->Shutdown(); });
  Do([&] { EXPECT_FALSE(sink->AdaptationLimitsFor(ticket).has_value()); });
  Destroy();
  Do([&] { EXPECT_FALSE(sink->AdaptationLimitsFor(ticket).has_value()); });
}

TEST_F(MachineTest, ConfigValidationEnforcesTheSettingRange) {
  PlaybackStateMachine::Config config;
  EXPECT_TRUE(PlaybackStateMachine::ValidateConfig(config).ok());
  config.preroll_ms = 0;
  EXPECT_TRUE(PlaybackStateMachine::ValidateConfig(config).ok());
  config.preroll_ms = 10000;
  EXPECT_TRUE(PlaybackStateMachine::ValidateConfig(config).ok());
  config.preroll_ms = -1;
  EXPECT_FALSE(PlaybackStateMachine::ValidateConfig(config).ok());
  config.preroll_ms = 10001;
  EXPECT_FALSE(PlaybackStateMachine::ValidateConfig(config).ok());
  config.preroll_ms = 200;
  config.max_recreate_attempts = -1;
  EXPECT_FALSE(PlaybackStateMachine::ValidateConfig(config).ok());
  config.max_recreate_attempts = 2;
  config.recreate_progress_ms = 1;
  EXPECT_TRUE(PlaybackStateMachine::ValidateConfig(config).ok());
  config.recreate_progress_ms = 0;
  EXPECT_FALSE(PlaybackStateMachine::ValidateConfig(config).ok());
}

class TrackSwitchTest : public MachineTest {
 protected:
  static std::shared_ptr<const penumbra::StreamInfo> AudioRate(
      int32_t sample_rate) {
    penumbra::StreamInfo info = AudioStream().info;
    std::get<penumbra::AudioInfo>(info.format).sample_rate = sample_rate;
    return std::make_shared<const penumbra::StreamInfo>(info);
  }

  static std::shared_ptr<const penumbra::StreamInfo> VideoWidth(int32_t width) {
    penumbra::StreamInfo info = VideoStream().info;
    std::get<penumbra::VideoInfo>(info.format).coded_width = width;
    return std::make_shared<const penumbra::StreamInfo>(info);
  }

  void Describe(int64_t duration_ms) {
    Create();
    Load(duration_ms);
    source_->restartable = true;
    source_->description.audio_tracks = {
        {.id = "a-en",
         .kind = player::AudioTrackKind::kMain,
         .label = "English",
         .language = "en",
         .enabled = true},
        {.id = "a-es",
         .kind = player::AudioTrackKind::kAlternative,
         .label = "Spanish",
         .language = "es",
         .enabled = false}};
    source_->description.video_tracks = {
        {.id = "v-low",
         .kind = player::VideoTrackKind::kMain,
         .label = "low",
         .language = "",
         .selected = true,
         .height = 360,
         .bitrate_bps = 500000,
         .codec = "avc1"},
        {.id = "v-high",
         .kind = player::VideoTrackKind::kAlternative,
         .label = "high",
         .language = "",
         .selected = false,
         .height = 720,
         .bitrate_bps = 2000000,
         .codec = "avc1"}};
  }

  void ToPlayingSwitchable(int64_t duration_ms = 6000) {
    Describe(duration_ms);
    Open();
    Preroll();
    StartPlayback();
    PortState(PlayerState::kPresenting);
    Pull();
  }

  bool SelectAudio(std::string_view id) {
    bool accepted = false;
    Do([&] { accepted = machine_->SelectAudioTrack(id); });
    return accepted;
  }

  std::string SelectedAudio() {
    std::string id;
    Do([&] { id = machine_->SelectedAudioTrackId(); });
    return id;
  }

  bool SelectVideo(std::string_view id) {
    bool accepted = false;
    Do([&] { accepted = machine_->SelectVideoTrack(id); });
    return accepted;
  }

  static int32_t SampleRateOf(const penumbra::EncodedSample& sample) {
    return sample.config_change == nullptr
               ? 0
               : std::get<penumbra::AudioInfo>(sample.config_change->format)
                     .sample_rate;
  }

  static int32_t WidthOf(const penumbra::EncodedSample& sample) {
    return sample.config_change == nullptr
               ? 0
               : std::get<penumbra::VideoInfo>(sample.config_change->format)
                     .coded_width;
  }

  std::vector<penumbra::EncodedSample> Written(uint32_t track,
                                               size_t from) const {
    std::vector<penumbra::EncodedSample> samples;
    const auto& all = port_.LatestPlayer()->Samples();
    for (size_t i = from; i < all.size(); ++i) {
      if (all[i].track_id == track) {
        samples.push_back(all[i]);
      }
    }
    return samples;
  }

  static bool NoSwitchEvents(const Names& names) {
    return std::ranges::none_of(names, [](const std::string& name) {
      return name == "seeking" || name == "seeked" || name == "waiting";
    });
  }
};

TEST_F(TrackSwitchTest, AnAudioSwitchWhilePlayingSplicesAtTheCommitPoint) {
  ToPlayingSwitchable();
  const size_t before = Fake()->Samples().size();
  const std::vector<int64_t> old_audio = WrittenMs(kAudioTrack, 0);
  const std::vector<int64_t> old_video = WrittenMs(kVideoTrack, 0);
  ASSERT_EQ(old_audio, (std::vector<int64_t>{0, 100, 200, 300, 400, 500}));
  source_->pending_configuration[kAudioTrack] = AudioRate(44100);
  ASSERT_TRUE(SelectAudio("a-es"));
  ASSERT_EQ(source_->restarts.size(), 1U);
  EXPECT_EQ(source_->restarts[0].track_id, kAudioTrack);
  EXPECT_EQ(source_->restarts[0].ticket, source_->seek_ticket);
  EXPECT_EQ(source_->restarts[0].window.earliest,
            MediaTime::FromMilliseconds(600));
  EXPECT_EQ(source_->restarts[0].start, MediaTime::FromMilliseconds(600));
  EXPECT_EQ(SelectedAudio(), "a-es");
  Grant(kVideoTrack, 3);
  Grant(kAudioTrack, 6);
  EXPECT_EQ(WrittenMs(kAudioTrack, before),
            (std::vector<int64_t>{600, 700, 800, 900, 1000, 1100}));
  const std::vector<penumbra::EncodedSample> audio =
      Written(kAudioTrack, before);
  EXPECT_EQ(SampleRateOf(audio.front()), 44100);
  for (size_t i = 1; i < audio.size(); ++i) {
    EXPECT_EQ(audio[i].config_change, nullptr);
  }
  EXPECT_EQ(WrittenMs(kVideoTrack, before),
            (std::vector<int64_t>{600, 700, 800}));
  EXPECT_EQ(WrittenMs(kAudioTrack, 0).size(), 12U);
  EXPECT_EQ(WrittenMs(kVideoTrack, 0).size(), old_video.size() + 3);
  EXPECT_TRUE(Fake()->Truncations().empty());
  EXPECT_EQ(port_.PlayersCreated(), 1);
  EXPECT_TRUE(source_->seeks.empty());
  EXPECT_TRUE(NoSwitchEvents(Pull()));
  EXPECT_GE(machine_->GetReadyState(), ReadyState::kHaveFutureData);
}

TEST_F(TrackSwitchTest, AVideoSwitchJoinsAtTheFirstAccessPointAfterTheLead) {
  config_.buffer.forward_goal_ms = 3000;
  Describe(6000);
  source_->mark_access_points = true;
  source_->keyframe_interval_ms = 500;
  Open();
  Preroll();
  StartPlayback();
  PortState(PlayerState::kPresenting);
  Pull();
  const size_t before = Fake()->Samples().size();
  source_->pending_configuration[kVideoTrack] = VideoWidth(1280);
  ASSERT_TRUE(SelectVideo("v-high"));
  ASSERT_EQ(source_->restarts.size(), 1U);
  EXPECT_EQ(source_->restarts[0].track_id, kVideoTrack);
  EXPECT_EQ(source_->restarts[0].window.earliest,
            MediaTime::FromMilliseconds(1600));
  EXPECT_EQ(source_->restarts[0].start, MediaTime::FromMilliseconds(2000));
  Grant(kVideoTrack, 30);
  const std::vector<int64_t> video = WrittenMs(kVideoTrack, before);
  ASSERT_GE(video.size(), 20U);
  for (size_t i = 0; i < video.size(); ++i) {
    EXPECT_EQ(video[i], 600 + (static_cast<int64_t>(i) * 100));
  }
  const std::vector<penumbra::EncodedSample> written =
      Written(kVideoTrack, before);
  size_t announced = 0;
  for (const penumbra::EncodedSample& sample : written) {
    if (sample.config_change != nullptr) {
      ++announced;
      EXPECT_EQ(sample.pts.value, 2000);
      EXPECT_TRUE(sample.key_frame);
      EXPECT_EQ(WidthOf(sample), 1280);
    }
  }
  EXPECT_EQ(announced, 1U);
  EXPECT_EQ(WrittenMs(kAudioTrack, 0),
            (std::vector<int64_t>{0, 100, 200, 300, 400, 500}));
  EXPECT_TRUE(NoSwitchEvents(Pull()));
}

TEST_F(TrackSwitchTest, ALateVideoDeliveryJoinsAtTheNextAccessPoint) {
  config_.buffer.forward_goal_ms = 3000;
  Describe(6000);
  source_->mark_access_points = true;
  source_->keyframe_interval_ms = 500;
  Open();
  Preroll();
  StartPlayback();
  PortState(PlayerState::kPresenting);
  Pull();
  source_->Hold();
  source_->pending_configuration[kVideoTrack] = VideoWidth(1280);
  ASSERT_TRUE(SelectVideo("v-high"));
  ASSERT_EQ(source_->restarts.size(), 1U);
  EXPECT_EQ(source_->restarts[0].start, MediaTime::FromMilliseconds(2000));
  const size_t before = Fake()->Samples().size();
  Grant(kVideoTrack, 24);
  ASSERT_EQ(WrittenMs(kVideoTrack, before).size(), 24U);
  EXPECT_EQ(WrittenMs(kVideoTrack, before).back(), 2900);
  for (int round = 0; round < 5; ++round) {
    DeliverQueued();
  }
  EXPECT_TRUE(Fake()->Truncations().empty());
  const size_t joined = Fake()->Samples().size();
  Grant(kVideoTrack, 6);
  const std::vector<penumbra::EncodedSample> written =
      Written(kVideoTrack, joined);
  ASSERT_EQ(written.size(), 2U);
  EXPECT_EQ(written.front().pts.value, 3000);
  EXPECT_EQ(WidthOf(written.front()), 1280);
  EXPECT_TRUE(written.front().key_frame);
  for (size_t i = 1; i < written.size(); ++i) {
    EXPECT_EQ(written[i].pts.value, 3000 + (static_cast<int64_t>(i) * 100));
  }
}

TEST_F(TrackSwitchTest, ASecondSelectionSupersedesTheFirst) {
  ToPlayingSwitchable();
  source_->Hold();
  source_->pending_configuration[kAudioTrack] = AudioRate(44100);
  ASSERT_TRUE(SelectAudio("a-es"));
  source_->pending_configuration[kAudioTrack] = AudioRate(32000);
  ASSERT_TRUE(SelectAudio("a-en"));
  EXPECT_EQ(source_->restarts.size(), 2U);
  EXPECT_EQ(source_->queued.size(), 1U);
  const size_t before = Fake()->Samples().size();
  DeliverQueued();
  Grant(kAudioTrack, 3);
  const std::vector<penumbra::EncodedSample> audio =
      Written(kAudioTrack, before);
  ASSERT_EQ(audio.size(), 3U);
  EXPECT_EQ(audio.front().pts.value, 600);
  EXPECT_EQ(SampleRateOf(audio.front()), 32000);
  EXPECT_TRUE(NoSwitchEvents(Pull()));
}

TEST_F(TrackSwitchTest, ASeekWhileReplacingSeeksTheSource) {
  ToPlayingSwitchable();
  source_->Hold();
  ASSERT_TRUE(SelectAudio("a-es"));
  Seek(4000);
  EXPECT_EQ(source_->seeks,
            (std::vector<MediaTime>{MediaTime::FromMilliseconds(4000)}));
  EXPECT_EQ(SelectedAudio(), "a-es");
  Do([this] { source_->Release(); });
  EXPECT_FALSE(machine_->GetError().has_value());
}

TEST_F(TrackSwitchTest, ASeekBeforeAJoinedSpliceSeeksTheSource) {
  ToPlayingSwitchable();
  ASSERT_TRUE(SelectAudio("a-es"));
  Grant(kAudioTrack, 6);
  ASSERT_TRUE(source_->seeks.empty());
  Seek(100);
  EXPECT_EQ(source_->seeks,
            (std::vector<MediaTime>{MediaTime::FromMilliseconds(100)}));
  EXPECT_EQ(SelectedAudio(), "a-es");
  Seek(2000);
  EXPECT_EQ(source_->seeks.size(), 2U);
}

TEST_F(TrackSwitchTest, ASeekWithinTheNewRunIsServedFromTheStore) {
  ToPlayingSwitchable();
  ASSERT_TRUE(SelectAudio("a-es"));
  Grant(kAudioTrack, 6);
  Seek(800);
  EXPECT_TRUE(source_->seeks.empty());
}

TEST_F(TrackSwitchTest, ASourceThatRefusesLeavesThePlayerAsItWas) {
  ToPlayingSwitchable();
  source_->restartable = false;
  const size_t before = Fake()->Samples().size();
  ASSERT_TRUE(SelectAudio("a-es"));
  EXPECT_TRUE(source_->restarts.empty());
  EXPECT_EQ(source_->audio_selections, (std::vector<std::string>{"a-es"}));
  Grant(kAudioTrack, 3);
  EXPECT_EQ(WrittenMs(kAudioTrack, before),
            (std::vector<int64_t>{600, 700, 800}));
  EXPECT_TRUE(Written(kAudioTrack, before).front().config_change == nullptr);
  EXPECT_TRUE(NoSwitchEvents(Pull()));
}

TEST_F(TrackSwitchTest, ASelectionTheSourceRejectsStartsNothing) {
  ToPlayingSwitchable();
  EXPECT_FALSE(SelectAudio("a-missing"));
  EXPECT_TRUE(source_->restarts.empty());
}

TEST_F(TrackSwitchTest, ATerminalSourceErrorDuringRestartStopsPlayback) {
  port_.SetTruncationGuard(penumbra::TimeDelta::FromMilliseconds(200));
  port_.SetDeferredEndReports(true);
  config_.buffer.forward_goal_ms = 3000;
  Describe(900);
  PreloadAuto();
  Open();
  Preroll(3);
  StartPlayback();
  PortState(PlayerState::kPresenting);
  ASSERT_EQ(machine_->GetNetworkState(), NetworkState::kIdle);
  Pull();
  source_->restart_error = Detail(base::ErrorCode::kNetworkRequestFailed);
  const size_t requests = source_->requests.size();
  EXPECT_TRUE(SelectAudio("a-es"));
  ASSERT_EQ(source_->restarts.size(), 1U);
  EXPECT_TRUE(source_->closed);
  EXPECT_EQ(source_->requests.size(), requests);
  EXPECT_EQ(Pull(), (Names{"error"}));
  ASSERT_TRUE(machine_->GetError().has_value());
  EXPECT_EQ(machine_->GetError()->code, MediaErrorCode::kNetwork);
  EXPECT_EQ(machine_->GetNetworkState(), NetworkState::kIdle);
}

TEST_F(TrackSwitchTest, SelectingTheCurrentTrackAgainStartsNothing) {
  ToPlayingSwitchable();
  ASSERT_TRUE(SelectAudio("a-en"));
  ASSERT_TRUE(SelectVideo("v-low"));
  EXPECT_TRUE(source_->restarts.empty());
}

TEST_F(TrackSwitchTest, ASelectionBeforeTheSourceOpensStartsNothing) {
  Describe(6000);
  EXPECT_FALSE(SelectAudio("a-es") && !source_->restarts.empty());
  EXPECT_TRUE(source_->restarts.empty());
}

TEST_F(TrackSwitchTest,
       AfterTheEndWasWrittenWithoutAGuardASelectionStartsNoRestart) {
  config_.buffer.forward_goal_ms = 3000;
  Describe(900);
  PreloadAuto();
  Open();
  Preroll(3);
  TryGrant(kAudioTrack, 3);
  ASSERT_TRUE(Fake()->InputEnded(kAudioTrack));
  ASSERT_TRUE(SelectAudio("a-es"));
  EXPECT_TRUE(source_->restarts.empty());
  EXPECT_EQ(source_->audio_selections, (std::vector<std::string>{"a-es"}));
  EXPECT_FALSE(machine_->GetError().has_value());
}

TEST_F(TrackSwitchTest,
       ATruncatingPortRecallsFromTheSpliceAndWritesTheEndAgain) {
  port_.SetTruncationGuard(penumbra::TimeDelta::FromMilliseconds(200));
  port_.SetDeferredEndReports(true);
  config_.buffer.forward_goal_ms = 3000;
  Describe(900);
  PreloadAuto();
  Open();
  Preroll(3);
  Grant(kAudioTrack, 3);
  ASSERT_TRUE(Fake()->InputEnded(kAudioTrack));
  SetMediaTime(300);
  source_->pending_configuration[kAudioTrack] = AudioRate(44100);
  ASSERT_TRUE(SelectAudio("a-es"));
  ASSERT_EQ(source_->restarts.size(), 1U);
  EXPECT_EQ(source_->restarts[0].window.earliest,
            MediaTime::FromMilliseconds(500));
  ASSERT_EQ(Fake()->Truncations().size(), 1U);
  EXPECT_EQ(Fake()->Truncations()[0].track_id, kAudioTrack);
  EXPECT_EQ(Fake()->Truncations()[0].from, MediaTime::FromMilliseconds(500));
  EXPECT_FALSE(Fake()->InputEnded(kAudioTrack));
  const size_t before = Fake()->Samples().size();
  Grant(kAudioTrack, 10);
  const std::vector<penumbra::EncodedSample> audio =
      Written(kAudioTrack, before);
  ASSERT_EQ(audio.size(), 4U);
  EXPECT_EQ(audio.front().pts.value, 500);
  EXPECT_EQ(SampleRateOf(audio.front()), 44100);
  EXPECT_EQ(audio.back().pts.value, 800);
  EXPECT_EQ(WrittenMs(kAudioTrack, 0),
            (std::vector<int64_t>{0, 100, 200, 300, 400, 500, 600, 700, 800}));
  EXPECT_FALSE(Fake()->InputEnded(kAudioTrack));
  Grant(kAudioTrack, 1);
  EXPECT_TRUE(Fake()->InputEnded(kAudioTrack));
  EXPECT_EQ(Fake()->Truncations().size(), 1U);
  EXPECT_GE(machine_->GetReadyState(), ReadyState::kHaveFutureData);
  EXPECT_FALSE(machine_->GetError().has_value());
}

TEST_F(TrackSwitchTest, ARecalledPictureChangeIsForgotten) {
  port_.SetTruncationGuard(penumbra::TimeDelta::FromMilliseconds(200));
  config_.buffer.forward_goal_ms = 3000;
  Describe(6000);
  source_->mark_access_points = true;
  source_->keyframe_interval_ms = 2000;
  Open();
  Preroll();
  StartPlayback();
  PortState(PlayerState::kPresenting);
  const auto sized = [](int32_t width, int32_t height) {
    penumbra::StreamInfo info = VideoStream().info;
    auto& video = std::get<penumbra::VideoInfo>(info.format);
    video.display_width = width;
    video.display_height = height;
    return std::make_shared<const penumbra::StreamInfo>(info);
  };
  source_->pending_configuration[kVideoTrack] = sized(360, 640);
  ASSERT_TRUE(SelectVideo("v-high"));
  Grant(kVideoTrack, 30);
  source_->keyframe_interval_ms = 500;
  source_->pending_configuration[kVideoTrack] = sized(1280, 720);
  ASSERT_TRUE(SelectVideo("v-low"));
  Grant(kVideoTrack, 30);
  SetMediaTime(1600);
  std::optional<pipeline::PictureInfo> current;
  Do([this, &current] { current = machine_->Picture(); });
  ASSERT_TRUE(current.has_value());
  EXPECT_EQ(current->display_width, 1280);
  EXPECT_EQ(current->display_height, 720);
}

TEST_F(TrackSwitchTest, ATruncatingPortNeverRecallsInsideTheGuard) {
  port_.SetTruncationGuard(penumbra::TimeDelta::FromMilliseconds(300));
  ToPlayingSwitchable();
  SetMediaTime(200);
  source_->pending_configuration[kAudioTrack] = AudioRate(44100);
  ASSERT_TRUE(SelectAudio("a-es"));
  ASSERT_EQ(source_->restarts.size(), 1U);
  EXPECT_EQ(source_->restarts[0].window.earliest,
            MediaTime::FromMilliseconds(500));
  ASSERT_EQ(Fake()->Truncations().size(), 1U);
  EXPECT_GE(Fake()->Truncations()[0].from, MediaTime::FromMilliseconds(500));
  const size_t before = Fake()->Samples().size();
  Grant(kAudioTrack, 3);
  EXPECT_EQ(WrittenMs(kAudioTrack, before),
            (std::vector<int64_t>{500, 600, 700}));
  EXPECT_FALSE(machine_->GetError().has_value());
  EXPECT_TRUE(NoSwitchEvents(Pull()));
}

TEST_F(TrackSwitchTest,
       ASpliceThePortsClockHasPassedMovesToTheNextAccessPoint) {
  port_.SetTruncationGuard(penumbra::TimeDelta::FromMilliseconds(200));
  ToPlayingSwitchable();
  Grant(kAudioTrack, 6);
  SetMediaTime(300);
  Fake()->FailNextTruncation(absl::OutOfRangeError("inside the guard"));
  Fake()->FailNextTruncation(absl::OutOfRangeError("inside the guard"));
  source_->pending_configuration[kAudioTrack] = AudioRate(44100);
  ASSERT_TRUE(SelectAudio("a-es"));
  EXPECT_EQ(port_.PlayersCreated(), 1);
  EXPECT_TRUE(source_->seeks.empty());
  ASSERT_EQ(Fake()->Truncations().size(), 1U);
  EXPECT_EQ(Fake()->Truncations()[0].from, MediaTime::FromMilliseconds(700));
  const size_t before = Fake()->Samples().size();
  Grant(kAudioTrack, 3);
  ASSERT_EQ(WrittenMs(kAudioTrack, before),
            (std::vector<int64_t>{700, 800, 900}));
  EXPECT_EQ(SampleRateOf(Written(kAudioTrack, before).front()), 44100);
  EXPECT_FALSE(machine_->GetError().has_value());
  EXPECT_TRUE(NoSwitchEvents(Pull()));
}

TEST_F(TrackSwitchTest, ARefusedSplicePastWhatThePortHoldsNeedsNoTruncation) {
  port_.SetTruncationGuard(penumbra::TimeDelta::FromMilliseconds(200));
  ToPlayingSwitchable();
  SetMediaTime(300);
  Fake()->FailNextTruncation(absl::OutOfRangeError("inside the guard"));
  source_->pending_configuration[kAudioTrack] = AudioRate(44100);
  const size_t before = Fake()->Samples().size();
  ASSERT_TRUE(SelectAudio("a-es"));
  EXPECT_EQ(port_.PlayersCreated(), 1);
  EXPECT_TRUE(source_->seeks.empty());
  EXPECT_TRUE(Fake()->Truncations().empty());
  Grant(kAudioTrack, 6);
  const std::vector<int64_t> written = WrittenMs(kAudioTrack, before);
  ASSERT_FALSE(written.empty());
  EXPECT_EQ(written.front(), 600);
  EXPECT_EQ(SampleRateOf(Written(kAudioTrack, before).front()), 44100);
  EXPECT_FALSE(machine_->GetError().has_value());
}

TEST_F(TrackSwitchTest, ARefusedSpliceThatRecallsNothingRecreatesThePlayer) {
  port_.SetTruncationGuard(penumbra::TimeDelta::FromMilliseconds(200));
  port_.SetDeferredEndReports(true);
  config_.buffer.forward_goal_ms = 3000;
  Describe(900);
  PreloadAuto();
  Open();
  Preroll(3);
  Grant(kAudioTrack, 3);
  ASSERT_TRUE(Fake()->InputEnded(kAudioTrack));
  source_->description.duration = MediaTime::FromMilliseconds(1500);
  SetMediaTime(700);
  Fake()->FailNextTruncation(absl::OutOfRangeError("inside the guard"));
  source_->pending_configuration[kAudioTrack] = AudioRate(44100);
  ASSERT_TRUE(SelectAudio("a-es"));
  ASSERT_EQ(source_->restarts.size(), 1U);
  EXPECT_EQ(source_->restarts[0].start, MediaTime::FromMilliseconds(900));
  ASSERT_EQ(port_.PlayersCreated(), 2);
  EXPECT_EQ(source_->seeks,
            (std::vector<MediaTime>{MediaTime::FromMilliseconds(700)}));
  EXPECT_FALSE(machine_->GetError().has_value());
  Grant(kAudioTrack, 4);
  ASSERT_EQ(WrittenMs(kAudioTrack, 0),
            (std::vector<int64_t>{700, 800, 900, 1000}));
  EXPECT_EQ(SampleRateOf(Written(kAudioTrack, 0).front()), 44100);
}

TEST_F(TrackSwitchTest, ATruncationThatFailsRecreatesThePlayerAndRefetches) {
  port_.SetTruncationGuard(penumbra::TimeDelta::FromMilliseconds(200));
  ToPlayingSwitchable();
  SetMediaTime(300);
  Fake()->FailNextTruncation(
      absl::FailedPreconditionError("track has reported its end"));
  source_->pending_configuration[kAudioTrack] = AudioRate(44100);
  ASSERT_TRUE(SelectAudio("a-es"));
  ASSERT_EQ(port_.PlayersCreated(), 2);
  EXPECT_EQ(source_->seeks,
            (std::vector<MediaTime>{MediaTime::FromMilliseconds(300)}));
  EXPECT_FALSE(machine_->GetError().has_value());
  Grant(kAudioTrack, 3);
  EXPECT_EQ(WrittenMs(kAudioTrack, 0), (std::vector<int64_t>{300, 400, 500}));
  EXPECT_EQ(SampleRateOf(Written(kAudioTrack, 0).front()), 44100);
  EXPECT_EQ(Pull(), (Names{"timeupdate", "waiting"}));
}

TEST_F(TrackSwitchTest, AReplacementThatEndsUnjoinedOnAnOpenRunRefetches) {
  ToPlayingSwitchable();
  source_->Hold();
  ASSERT_TRUE(SelectAudio("a-es"));
  ASSERT_EQ(source_->queued.size(), 1U);
  SetMediaTime(200);
  Do([this] {
    source_->queued.clear();
    penumbra::EncodedSample sample;
    sample.track_id = kAudioTrack;
    sample.data = penumbra::SharedBytes::Adopt({1, 2, 3, 4});
    sample.pts = {.value = 600, .time_base = penumbra::Rational::Of(1, 1000)};
    sample.duration = {.value = 100,
                       .time_base = penumbra::Rational::Of(1, 1000)};
    sample.key_frame = false;
    sample.config_change =
        std::make_shared<const penumbra::StreamInfo>(AudioStream().info);
    std::vector<penumbra::EncodedSample> samples;
    samples.push_back(std::move(sample));
    source_->sink->OnSamples(source_->seek_ticket, kAudioTrack,
                             std::move(samples));
  });
  EXPECT_TRUE(source_->seeks.empty());
  Do([this] {
    source_->sink->OnEndOfStream(source_->seek_ticket, kAudioTrack);
  });
  EXPECT_EQ(source_->seeks,
            (std::vector<MediaTime>{MediaTime::FromMilliseconds(200)}));
  EXPECT_EQ(port_.PlayersCreated(), 1);
  const Names names = Pull();
  EXPECT_EQ(std::count(names.begin(), names.end(), "seeking"), 0);
  EXPECT_EQ(std::count(names.begin(), names.end(), "seeked"), 0);
  EXPECT_FALSE(machine_->GetError().has_value());
}

TEST_F(TrackSwitchTest,
       AReplacementThatEndsUnjoinedOnAnEndedRunChangesNothing) {
  config_.buffer.forward_goal_ms = 3000;
  Describe(900);
  PreloadAuto();
  Open();
  Preroll(1);
  source_->Hold();
  ASSERT_TRUE(SelectAudio("a-es"));
  ASSERT_EQ(source_->restarts.size(), 1U);
  Do([this] { source_->queued.clear(); });
  Do([this] {
    source_->sink->OnEndOfStream(source_->seek_ticket, kAudioTrack);
  });
  EXPECT_TRUE(source_->seeks.empty());
  const size_t before = Fake()->Samples().size();
  Grant(kAudioTrack, 9);
  EXPECT_EQ(WrittenMs(kAudioTrack, before),
            (std::vector<int64_t>{300, 400, 500, 600, 700, 800}));
  EXPECT_FALSE(machine_->GetError().has_value());
}

TEST_F(TrackSwitchTest, ABufferedSeekAcrossAConfigurationChangeAnnouncesIt) {
  Describe(6000);
  source_->Hold();
  Open();
  DeliverQueued();
  source_->pending_configuration[kVideoTrack] = VideoWidth(1280);
  DeliverQueued();
  DeliverQueued();
  Grant(kVideoTrack, 3);
  Grant(kAudioTrack, 3);
  PortState(PlayerState::kReady);
  Pull();
  Grant(kVideoTrack, 3);
  Grant(kAudioTrack, 3);
  Seek(100);
  EXPECT_TRUE(source_->seeks.empty());
  Grant(kVideoTrack, 5);
  const std::vector<penumbra::EncodedSample> video = Written(kVideoTrack, 0);
  ASSERT_EQ(video.size(), 5U);
  std::vector<int32_t> widths(video.size());
  std::ranges::transform(video, widths.begin(), WidthOf);
  EXPECT_EQ(widths, (std::vector<int32_t>{640, 0, 1280, 0, 0}));
}

TEST_F(TrackSwitchTest, ASpliceDoesNotLowerTheReadyState) {
  port_.SetTruncationGuard(penumbra::TimeDelta::FromMilliseconds(200));
  ToPlayingSwitchable();
  ASSERT_GE(machine_->GetReadyState(), ReadyState::kHaveFutureData);
  SetMediaTime(300);
  ASSERT_TRUE(SelectAudio("a-es"));
  EXPECT_GE(machine_->GetReadyState(), ReadyState::kHaveFutureData);
  Grant(kAudioTrack, 3);
  EXPECT_GE(machine_->GetReadyState(), ReadyState::kHaveFutureData);
  EXPECT_TRUE(NoSwitchEvents(Pull()));
}

TEST_F(TrackSwitchTest, ASelectionAfterPlaybackEndedStartsNoRestart) {
  Describe(600);
  PreloadAuto();
  Open();
  Preroll();
  StartPlayback();
  PortState(PlayerState::kPresenting);
  Feed(1);
  ASSERT_EQ(machine_->GetState(), S::kEnded);
  ASSERT_TRUE(SelectAudio("a-es"));
  EXPECT_TRUE(source_->restarts.empty());
}

class OverloadRestartTest : public TrackSwitchTest {
 protected:
  void ShapeLadder(int32_t buffered_height) {
    std::get<penumbra::VideoInfo>(source_->description.streams[0].info.format)
        .coded_height = buffered_height;
    source_->description.video_tracks = {
        {.id = "v-low",
         .kind = player::VideoTrackKind::kMain,
         .label = "low",
         .language = "",
         .selected = true,
         .height = 360,
         .bitrate_bps = 500000,
         .codec = "avc1"},
        {.id = "v-high",
         .kind = player::VideoTrackKind::kAlternative,
         .label = "high",
         .language = "",
         .selected = false,
         .height = 1080,
         .bitrate_bps = 4000000,
         .codec = "avc1"}};
    source_->restartable = true;
    source_->video_replacement = VideoReplacement::kAvailable;
    source_->mark_access_points = true;
    source_->keyframe_interval_ms = 500;
  }

  void DescribeLadder(int32_t buffered_height) {
    config_.buffer.forward_goal_ms = 3000;
    Describe(6000);
    ShapeLadder(buffered_height);
  }

  void ToPlayingLadder(int32_t buffered_height) {
    DescribeLadder(buffered_height);
    Open();
    Preroll();
    StartPlayback();
    PortState(PlayerState::kPresenting);
    Pull();
  }

  static std::shared_ptr<const penumbra::StreamInfo> VideoHeight(
      int32_t height) {
    penumbra::StreamInfo info = VideoStream().info;
    std::get<penumbra::VideoInfo>(info.format).coded_height = height;
    return std::make_shared<const penumbra::StreamInfo>(info);
  }

  static int32_t HeightOf(const penumbra::EncodedSample& sample) {
    return sample.config_change == nullptr
               ? 0
               : std::get<penumbra::VideoInfo>(sample.config_change->format)
                     .coded_height;
  }

  void Tick(const penumbra::OutputConditions& conditions) {
    Fake()->SetOutputConditions(conditions);
    env_.FastForwardBy(absl::Milliseconds(config_.timeupdate_interval_ms));
  }

  void ReportOverload(int32_t height) {
    Tick({.display_width = 0, .display_height = 0, .overload_height = height});
  }
};

TEST_F(OverloadRestartTest, ALoweredOverloadReplacesTheBufferedVideoOnce) {
  ToPlayingLadder(1080);
  const size_t before = Fake()->Samples().size();
  const std::vector<int64_t> old_audio = WrittenMs(kAudioTrack, 0);
  source_->pending_configuration[kVideoTrack] = VideoHeight(360);
  ReportOverload(1080);
  ASSERT_EQ(source_->restarts.size(), 1U);
  EXPECT_EQ(source_->restarts[0].track_id, kVideoTrack);
  EXPECT_EQ(source_->restarts[0].ticket, source_->seek_ticket);
  EXPECT_EQ(source_->restarts[0].window.earliest,
            MediaTime::FromMilliseconds(1600));
  EXPECT_EQ(source_->restarts[0].start, MediaTime::FromMilliseconds(2000));
  Grant(kVideoTrack, 30);
  const std::vector<penumbra::EncodedSample> written =
      Written(kVideoTrack, before);
  size_t announced = 0;
  for (const penumbra::EncodedSample& sample : written) {
    if (sample.config_change != nullptr) {
      ++announced;
      EXPECT_EQ(sample.pts.value, 2000);
      EXPECT_EQ(HeightOf(sample), 360);
    }
  }
  EXPECT_EQ(announced, 1U);
  EXPECT_EQ(WrittenMs(kAudioTrack, 0), old_audio);
  EXPECT_TRUE(source_->seeks.empty());
  EXPECT_EQ(port_.PlayersCreated(), 1);
  EXPECT_TRUE(NoSwitchEvents(Pull()));
}

TEST_F(OverloadRestartTest, TheSameOverloadAgainRestartsNothing) {
  ToPlayingLadder(1080);
  source_->pending_configuration[kVideoTrack] = VideoHeight(360);
  ReportOverload(1080);
  ASSERT_EQ(source_->restarts.size(), 1U);
  ReportOverload(1080);
  ReportOverload(2160);
  ReportOverload(0);
  EXPECT_EQ(source_->restarts.size(), 1U);
}

TEST_F(OverloadRestartTest, ADisplayChangeRestartsNothing) {
  ToPlayingLadder(1080);
  Tick({.display_width = 1280, .display_height = 720, .overload_height = 0});
  Tick({.display_width = 320, .display_height = 180, .overload_height = 0});
  EXPECT_TRUE(source_->restarts.empty());
}

TEST_F(OverloadRestartTest, VideoBelowTheOverloadIsLeftToPlayOut) {
  ToPlayingLadder(360);
  ReportOverload(720);
  EXPECT_TRUE(source_->restarts.empty());
  ReportOverload(361);
  EXPECT_TRUE(source_->restarts.empty());
}

TEST_F(OverloadRestartTest, TheSourceIsAskedForAReplacementBelowTheOverload) {
  ToPlayingLadder(1080);
  source_->pending_configuration[kVideoTrack] = VideoHeight(360);
  ReportOverload(720);
  ASSERT_EQ(source_->replacement_queries.size(), 1U);
  EXPECT_EQ(source_->replacement_queries[0], 720);
  EXPECT_EQ(source_->restarts.size(), 1U);
}

TEST_F(OverloadRestartTest, AnUnavailableReplacementIsNotRetried) {
  ToPlayingLadder(1080);
  source_->video_replacement = VideoReplacement::kUnavailable;
  ReportOverload(360);
  EXPECT_TRUE(source_->restarts.empty());
  EXPECT_EQ(source_->replacement_queries.size(), 1U);
  source_->video_replacement = VideoReplacement::kAvailable;
  env_.FastForwardBy(absl::Milliseconds(config_.timeupdate_interval_ms));
  env_.FastForwardBy(absl::Milliseconds(config_.timeupdate_interval_ms));
  EXPECT_TRUE(source_->restarts.empty());
  EXPECT_EQ(source_->replacement_queries.size(), 1U);
}

TEST_F(OverloadRestartTest, AnUndecidedReplacementIsAskedAgainAtTheNextTick) {
  ToPlayingLadder(1080);
  source_->video_replacement = VideoReplacement::kUndecided;
  ReportOverload(1080);
  EXPECT_TRUE(source_->restarts.empty());
  source_->video_replacement = VideoReplacement::kAvailable;
  source_->pending_configuration[kVideoTrack] = VideoHeight(360);
  env_.FastForwardBy(absl::Milliseconds(config_.timeupdate_interval_ms));
  EXPECT_EQ(source_->restarts.size(), 1U);
  env_.FastForwardBy(absl::Milliseconds(config_.timeupdate_interval_ms));
  EXPECT_EQ(source_->restarts.size(), 1U);
}

TEST_F(OverloadRestartTest, AManualVideoChoiceKeepsTheBufferedVideo) {
  ToPlayingLadder(1080);
  ASSERT_TRUE(SelectVideo("v-low"));
  ReportOverload(1080);
  EXPECT_TRUE(source_->restarts.empty());
}

TEST_F(OverloadRestartTest, ClearingTheManualChoiceHandsTheOverloadBack) {
  ToPlayingLadder(1080);
  ASSERT_TRUE(SelectVideo("v-low"));
  bool cleared = false;
  Do([&] { cleared = machine_->ClearVideoTrackSelection(); });
  ASSERT_TRUE(cleared);
  source_->pending_configuration[kVideoTrack] = VideoHeight(360);
  ReportOverload(1080);
  EXPECT_EQ(source_->restarts.size(), 1U);
}

TEST_F(OverloadRestartTest, AManualChoiceTheSourceDropsHandsTheOverloadBack) {
  ToPlayingLadder(1080);
  ASSERT_TRUE(SelectVideo("v-low"));
  ReportOverload(1080);
  EXPECT_TRUE(source_->restarts.empty());
  source_->video_selection_manual = false;
  source_->pending_configuration[kVideoTrack] = VideoHeight(360);
  ReportOverload(720);
  EXPECT_EQ(source_->restarts.size(), 1U);
}

TEST_F(OverloadRestartTest, ARefusingSourceIsAskedAgainAtTheNextTick) {
  ToPlayingLadder(1080);
  source_->restartable = false;
  ReportOverload(1080);
  EXPECT_TRUE(source_->restarts.empty());
  source_->restartable = true;
  source_->pending_configuration[kVideoTrack] = VideoHeight(360);
  env_.FastForwardBy(absl::Milliseconds(config_.timeupdate_interval_ms));
  ASSERT_EQ(source_->restarts.size(), 1U);
  env_.FastForwardBy(absl::Milliseconds(config_.timeupdate_interval_ms));
  EXPECT_EQ(source_->restarts.size(), 1U);
}

TEST_F(OverloadRestartTest, ALowerOverloadAfterTheSpliceFindsNothingToReplace) {
  ToPlayingLadder(1080);
  source_->pending_configuration[kVideoTrack] = VideoHeight(360);
  ReportOverload(1080);
  ASSERT_EQ(source_->restarts.size(), 1U);
  Grant(kVideoTrack, 30);
  ReportOverload(720);
  EXPECT_EQ(source_->restarts.size(), 1U);
}

TEST_F(OverloadRestartTest, ANewLoadForgetsAnOverloadThatWasNotActedOn) {
  ToPlayingLadder(1080);
  source_->restartable = false;
  ReportOverload(1080);
  ASSERT_TRUE(source_->restarts.empty());
  Load(6000);
  ShapeLadder(1080);
  Open();
  Preroll();
  StartPlayback();
  PortState(PlayerState::kPresenting);
  Pull();
  env_.FastForwardBy(absl::Milliseconds(config_.timeupdate_interval_ms));
  env_.FastForwardBy(absl::Milliseconds(config_.timeupdate_interval_ms));
  EXPECT_TRUE(source_->restarts.empty());
}

TEST_F(MachineTest, ALiveSourceJoinsAtItsStartPositionInsideTheWindow) {
  LoadLive();
  Open();
  const Names names = Pull();
  EXPECT_EQ(Count(names, "liveedgechange"), 1U);
  EXPECT_EQ(CurrentMs(), 14000);
  Do([this] {
    EXPECT_TRUE(machine_->IsAtLiveEdge());
    ASSERT_TRUE(machine_->GetSeekableRange().has_value());
    EXPECT_EQ(machine_->GetSeekableRange()->start, MediaTime::Zero());
    EXPECT_EQ(machine_->GetSeekableRange()->end, MediaTime::FromSeconds(20));
    EXPECT_EQ(machine_->LiveLatency(), penumbra::TimeDelta::FromSeconds(6));
    EXPECT_EQ(machine_->TargetLatency(), penumbra::TimeDelta::FromSeconds(6));
  });
  EXPECT_EQ(Fake()->Config().timeline,
            (penumbra::Timeline{.duration = MediaTime::Infinite(),
                                .seekable = penumbra::TimeRange{
                                    .start = MediaTime::Zero(),
                                    .end = MediaTime::FromSeconds(20)}}));
}

TEST_F(MachineTest, ALiveJoinSeeksThePortAndNotTheSource) {
  LoadLive();
  Open();
  EXPECT_EQ(Fake()->Seeks(),
            std::vector<MediaTime>{MediaTime::FromSeconds(14)});
  EXPECT_TRUE(source_->seeks.empty());
  EXPECT_EQ(CurrentMs(), 14000);
  const Names names = Pull();
  EXPECT_EQ(Count(names, "seeking"), 0U);
  EXPECT_EQ(Count(names, "seeked"), 0U);
}

TEST_F(MachineTest, ALiveJoinFeedsThePortFromTheSourceItDidNotSeek) {
  ToLivePlaying();
  EXPECT_EQ(Fake()->Seeks().size(), 1U);
  ASSERT_FALSE(WrittenMs(kVideoTrack, 0).empty());
  EXPECT_EQ(WrittenMs(kVideoTrack, 0).front(), 14000);
  ASSERT_FALSE(WrittenMs(kAudioTrack, 0).empty());
  EXPECT_EQ(WrittenMs(kAudioTrack, 0).front(), 14000);
}

TEST_F(MachineTest, ALiveJoinNearTheWindowStartDoesNotFallBackToZero) {
  LoadLive();
  source_->description.start_position = MediaTime::FromSeconds(1);
  source_->first_sample_ms = 1000;
  Open();
  EXPECT_EQ(Fake()->Seeks(), std::vector<MediaTime>{MediaTime::FromSeconds(1)});
  EXPECT_EQ(CurrentMs(), 1000);
}

TEST_F(MachineTest, APortThatCannotSeekToTheJoinPositionFailsTheLoad) {
  LoadLive();
  port_.FailNextPlayerSeek(absl::InternalError("seek refused"));
  Open();
  EXPECT_EQ(Count(Pull(), "error"), 1U);
  EXPECT_EQ(port_.PlayersCreated(), 1U);
}

TEST_F(MachineTest, ThePositionAfterALiveJoinFollowsThePortClock) {
  ToLiveReady();
  EXPECT_EQ(CurrentMs(), 14000);
  SetMediaTime(14500);
  EXPECT_EQ(CurrentMs(), 14500);
}

TEST_F(MachineTest, AJoinThatPlayedOnceWarnsWhenItFallsBehind) {
  ToLivePlaying();
  PublishLive(Window(40, 60));
  EXPECT_EQ(Count(Pull(), "warning"), 1U);
}

TEST_F(MachineTest, ARequestedStartBeatsTheLiveJoinPosition) {
  Create();
  Load();
  source_->description.duration = MediaTime::Infinite();
  source_->description.live = Window(0, 20);
  source_->description.start_position = MediaTime::FromSeconds(14);
  Seek(5000);
  Open();
  EXPECT_EQ(Fake()->Seeks(), std::vector<MediaTime>{MediaTime::FromSeconds(5)});
  Do([this] { EXPECT_FALSE(machine_->IsAtLiveEdge()); });
}

TEST_F(MachineTest, AVodSourceHasNoLiveState) {
  ToReady();
  Do([this] {
    EXPECT_FALSE(machine_->IsAtLiveEdge());
    EXPECT_FALSE(machine_->LiveLatency().has_value());
    EXPECT_FALSE(machine_->TargetLatency().has_value());
    EXPECT_FALSE(machine_->SeekToLive().ok());
  });
  EXPECT_TRUE(Fake()->Seeks().empty());
}

TEST_F(MachineTest, SeekToLiveLandsOnTheLivePosition) {
  ToLivePlaying();
  Seek(2000);
  Names names = Pull();
  EXPECT_EQ(Count(names, "liveedgechange"), 1U);
  Do([this] {
    EXPECT_FALSE(machine_->IsAtLiveEdge());
    EXPECT_EQ(machine_->LiveLatency(), penumbra::TimeDelta::FromSeconds(18));
  });
  PublishLive(Window(4, 24));
  Do([this] { EXPECT_TRUE(machine_->SeekToLive().ok()); });
  EXPECT_EQ(Fake()->Seeks().back(), MediaTime::FromSeconds(18));
  names = Pull();
  EXPECT_EQ(Count(names, "liveedgechange"), 1U);
  EXPECT_EQ(Count(names, "warning"), 0U);
  Do([this] { EXPECT_TRUE(machine_->IsAtLiveEdge()); });
}

TEST_F(MachineTest, APausedPlayheadLosesTheLiveEdgeWithoutBeingMoved) {
  ToLivePlaying();
  Pause();
  Pull();
  PublishLive(Window(4, 24));
  PublishLive(Window(6, 26));
  EXPECT_EQ(Count(Pull(), "liveedgechange"), 0U);
  Do([this] { EXPECT_TRUE(machine_->IsAtLiveEdge()); });
  PublishLive(Window(10, 30));
  EXPECT_EQ(Count(Pull(), "liveedgechange"), 1U);
  Do([this] { EXPECT_FALSE(machine_->IsAtLiveEdge()); });
  PublishLive(Window(40, 60));
  const Names names = Pull();
  EXPECT_EQ(Count(names, "liveedgechange"), 0U);
  EXPECT_EQ(Count(names, "warning"), 0U);
  EXPECT_TRUE(SeeksAfterJoin().empty());
  EXPECT_EQ(CurrentMs(), 14000);
}

TEST_F(MachineTest, ThePortTimelineFollowsTheLiveWindow) {
  ToLivePlaying();
  PublishLive(Window(4, 24));
  PublishLive(Window(4, 24));
  ASSERT_EQ(Fake()->Timelines().size(), 1U);
  EXPECT_EQ(Fake()->Timelines().back(),
            (penumbra::Timeline{.duration = MediaTime::Infinite(),
                                .seekable = penumbra::TimeRange{
                                    .start = MediaTime::FromSeconds(4),
                                    .end = MediaTime::FromSeconds(24)}}));
}

TEST_F(MachineTest, ResumingBehindTheWindowAfterAnImmediatePauseWarns) {
  ToLiveReady();
  StartPlayback();
  PortState(PlayerState::kPresenting);
  Pause();
  PublishLive(Window(40, 60));
  Pull();
  ASSERT_TRUE(SeeksAfterJoin().empty());
  StartPlayback();
  ASSERT_EQ(SeeksAfterJoin().size(), 1U);
  EXPECT_EQ(Fake()->Seeks().back(), MediaTime::FromSeconds(42));
  Pull();
  const MediaEvent& event = PulledEvent("warning");
  ASSERT_TRUE(event.detail.has_value());
  EXPECT_EQ(event.detail->code, base::ErrorCode::kLiveBehindWindow);
  EXPECT_EQ(event.detail->context.at("position_ms"), "14000");
}

TEST_F(MachineTest, ResumingBehindTheWindowSeeksPastItsStartAndWarns) {
  ToLivePlaying();
  Pause();
  PublishLive(Window(40, 60));
  Pull();
  ASSERT_TRUE(SeeksAfterJoin().empty());
  StartPlayback();
  ASSERT_EQ(SeeksAfterJoin().size(), 1U);
  EXPECT_EQ(Fake()->Seeks().back(), MediaTime::FromSeconds(42));
  const Names names = WithoutTimeUpdates(Pull());
  const auto warning = std::ranges::find(names, "warning");
  const auto seeking = std::ranges::find(names, "seeking");
  ASSERT_NE(warning, names.end());
  ASSERT_NE(seeking, names.end());
  EXPECT_LT(warning, seeking);
  const MediaEvent& event = PulledEvent("warning");
  ASSERT_TRUE(event.detail.has_value());
  EXPECT_EQ(event.detail->code, base::ErrorCode::kLiveBehindWindow);
  EXPECT_EQ(event.detail->severity, base::ErrorSeverity::kDegraded);
  EXPECT_EQ(event.detail->context.at("policy"), "seek_to_window_start");
  EXPECT_EQ(event.detail->context.at("position_ms"), "14000");
  EXPECT_EQ(event.detail->context.at("window_start_ms"), "40000");
  EXPECT_EQ(event.detail->context.at("destination_ms"), "42000");
  Do([this] { EXPECT_FALSE(machine_->GetError().has_value()); });
}

TEST_F(MachineTest, FallingBehindTheWindowWhilePlayingRecoversAtOnce) {
  ToLivePlaying();
  PublishLive(Window(40, 60));
  ASSERT_EQ(SeeksAfterJoin().size(), 1U);
  EXPECT_EQ(Fake()->Seeks().back(), MediaTime::FromSeconds(42));
  EXPECT_EQ(Count(Pull(), "warning"), 1U);
  PublishLive(Window(42, 62));
  EXPECT_EQ(SeeksAfterJoin().size(), 1U);
  EXPECT_EQ(Count(Pull(), "warning"), 0U);
}

TEST_F(MachineTest, TheSeekToLivePolicyRecoversAtTheLivePosition) {
  ToLivePlaying({.dvr_enabled = true,
                 .live_edge_threshold = penumbra::TimeDelta::FromSeconds(5),
                 .recovery = LiveBehindWindowRecovery::kSeekToLive});
  PublishLive(Window(40, 60));
  ASSERT_EQ(SeeksAfterJoin().size(), 1U);
  EXPECT_EQ(Fake()->Seeks().back(), MediaTime::FromSeconds(54));
  const Names names = Pull();
  EXPECT_EQ(Count(names, "warning"), 1U);
  EXPECT_EQ(PulledEvent("warning").detail->context.at("policy"),
            "seek_to_live");
  Do([this] { EXPECT_TRUE(machine_->IsAtLiveEdge()); });
}

TEST_F(MachineTest, TheErrorPolicyFailsPlaybackBehindTheWindow) {
  ToLivePlaying({.dvr_enabled = true,
                 .live_edge_threshold = penumbra::TimeDelta::FromSeconds(5),
                 .recovery = LiveBehindWindowRecovery::kError});
  PublishLive(Window(40, 60));
  const Names names = Pull();
  EXPECT_EQ(Count(names, "error"), 1U);
  EXPECT_EQ(Count(names, "warning"), 0U);
  EXPECT_EQ(Count(names, "liveedgechange"), 1U);
  Do([this] {
    ASSERT_TRUE(machine_->GetError().has_value());
    EXPECT_EQ(machine_->GetError()->code, MediaErrorCode::kNetwork);
    EXPECT_EQ(machine_->GetError()->detail.code,
              base::ErrorCode::kLiveBehindWindow);
    EXPECT_EQ(machine_->GetError()->detail.severity,
              base::ErrorSeverity::kFatal);
    EXPECT_EQ(machine_->GetError()->detail.context.at("policy"), "error");
    EXPECT_FALSE(machine_->IsAtLiveEdge());
  });
}

TEST_F(MachineTest, AJoinThatNeverStartedGoesToTheLivePositionSilently) {
  ToLiveReady();
  PublishLive(Window(40, 60));
  Pull();
  ASSERT_TRUE(SeeksAfterJoin().empty());
  StartPlayback();
  ASSERT_EQ(SeeksAfterJoin().size(), 1U);
  EXPECT_EQ(Fake()->Seeks().back(), MediaTime::FromSeconds(54));
  EXPECT_EQ(Count(Pull(), "warning"), 0U);
}

TEST_F(MachineTest, WithoutDvrTheSeekableRangeIsTheLiveRegion) {
  ToLivePlaying({.dvr_enabled = false,
                 .live_edge_threshold = penumbra::TimeDelta::FromSeconds(5),
                 .recovery = LiveBehindWindowRecovery::kSeekToWindowStart});
  Do([this] {
    ASSERT_TRUE(machine_->GetSeekableRange().has_value());
    EXPECT_EQ(machine_->GetSeekableRange()->start, MediaTime::FromSeconds(7));
    EXPECT_EQ(machine_->GetSeekableRange()->end, MediaTime::FromSeconds(20));
  });
  Pause();
  PublishLive(Window(10, 30));
  Pull();
  StartPlayback();
  ASSERT_EQ(SeeksAfterJoin().size(), 1U);
  EXPECT_EQ(Fake()->Seeks().back(), MediaTime::FromSeconds(19));
  EXPECT_EQ(Count(Pull(), "warning"), 1U);
  Seek(0);
  EXPECT_EQ(Fake()->Seeks().back(), MediaTime::FromSeconds(17));
  EXPECT_EQ(Count(Pull(), "liveedgechange"), 0U);
  Do([this] { EXPECT_TRUE(machine_->IsAtLiveEdge()); });
}

TEST_F(MachineTest, ALivePresentationThatEndsKeepsItsLastWindowSeekable) {
  ToLivePlaying();
  Do([this] {
    source_->sink->OnDurationChanged(MediaTime::FromSeconds(20));
    source_->sink->OnSeekableRangeChanged(
        SeekableRange{.start = MediaTime::FromSeconds(10),
                      .end = MediaTime::FromSeconds(20)});
    source_->sink->OnLiveTimelineChanged(std::nullopt);
  });
  const Names names = Pull();
  EXPECT_EQ(Count(names, "durationchange"), 1U);
  EXPECT_EQ(Count(names, "liveedgechange"), 1U);
  EXPECT_EQ(Count(names, "seeking"), 0U);
  Do([this] {
    EXPECT_EQ(machine_->GetDuration(), MediaTime::FromSeconds(20));
    ASSERT_TRUE(machine_->GetSeekableRange().has_value());
    EXPECT_EQ(machine_->GetSeekableRange()->start, MediaTime::FromSeconds(10));
    EXPECT_EQ(machine_->GetSeekableRange()->end, MediaTime::FromSeconds(20));
    EXPECT_FALSE(machine_->IsAtLiveEdge());
    EXPECT_FALSE(machine_->LiveLatency().has_value());
    EXPECT_FALSE(machine_->SeekToLive().ok());
  });
  ASSERT_FALSE(Fake()->Timelines().empty());
  EXPECT_EQ(Fake()->Timelines().back(),
            (penumbra::Timeline{.duration = MediaTime::FromSeconds(20),
                                .seekable = penumbra::TimeRange{
                                    .start = MediaTime::FromSeconds(10),
                                    .end = MediaTime::FromSeconds(20)}}));
  Seek(0);
  EXPECT_EQ(Fake()->Seeks().back(), MediaTime::FromSeconds(10));
}

TEST_F(MachineTest, ANewLoadClearsTheLiveState) {
  ToLivePlaying();
  Load();
  Open();
  Do([this] {
    EXPECT_FALSE(machine_->IsAtLiveEdge());
    EXPECT_FALSE(machine_->LiveLatency().has_value());
    EXPECT_EQ(machine_->CurrentTime(), MediaTime::Zero());
  });
}

TEST_F(MachineTest, AProducerReferenceGivesTheLatencyAgainstTheWallClock) {
  ToLivePlaying();
  Do([this] {
    EXPECT_FALSE(machine_->ProducerLatency(1006500000).has_value());
    source_->sink->OnProducerReference(
        {.presentation_time = MediaTime::FromSeconds(10),
         .wall_clock_unix_us = 1000000000});
    EXPECT_EQ(machine_->ProducerLatency(1006500000),
              penumbra::TimeDelta::FromMilliseconds(2500));
    EXPECT_EQ(machine_->GetProducerClock().Reference()->wall_clock_unix_us,
              1000000000);
  });
}

TEST_F(MachineTest, TheProducerLatencyFollowsTheNewestReference) {
  ToLivePlaying();
  Do([this] {
    source_->sink->OnProducerReference(
        {.presentation_time = MediaTime::FromSeconds(10),
         .wall_clock_unix_us = 1000000000});
    source_->sink->OnProducerReference(
        {.presentation_time = MediaTime::FromSeconds(12),
         .wall_clock_unix_us = 1003000000});
    EXPECT_EQ(machine_->ProducerLatency(1006500000),
              penumbra::TimeDelta::FromMilliseconds(1500));
  });
}

TEST_F(MachineTest, AVodSourceReportsNoProducerLatency) {
  ToReady();
  Do([this] {
    source_->sink->OnProducerReference(
        {.presentation_time = MediaTime::FromSeconds(1),
         .wall_clock_unix_us = 1000000000});
    EXPECT_FALSE(machine_->ProducerLatency(1006500000).has_value());
  });
}

TEST_F(MachineTest, ANewLoadClearsTheProducerReference) {
  ToLivePlaying();
  Do([this] {
    source_->sink->OnProducerReference(
        {.presentation_time = MediaTime::FromSeconds(10),
         .wall_clock_unix_us = 1000000000});
    EXPECT_TRUE(machine_->GetProducerClock().HasReference());
  });
  Load();
  Open();
  Do([this] { EXPECT_FALSE(machine_->GetProducerClock().HasReference()); });
}

class LiveCatchUpTest : public MachineTest {
 protected:
  LiveCatchUpTest() { config_.clock = &env_.clock(); }

  void ToLivePlayingAt(int64_t position_ms) {
    LoadLive();
    source_->description.start_position =
        MediaTime::FromMilliseconds(position_ms);
    source_->first_sample_ms = position_ms;
    Open();
    Preroll();
    Pull();
    StartPlayback();
    PortState(PlayerState::kPresenting);
    SetMediaTime(position_ms);
    Tick();
    Pull();
  }

  double PortRate() { return Fake()->Rates().back(); }

  double CatchUpRate() {
    double rate = 0.0;
    Do([this, &rate] { rate = machine_->GetLiveCatchUpRate(); });
    return rate;
  }

  double AppRate() {
    double rate = 0.0;
    Do([this, &rate] { rate = machine_->GetPlaybackRate(); });
    return rate;
  }

  void Advance(int64_t ms) {
    SetMediaTime(media_ms_ +
                 static_cast<int64_t>(static_cast<double>(ms) * PortRate()));
    env_.FastForwardBy(absl::Milliseconds(ms));
  }
};

TEST_F(LiveCatchUpTest, APlayheadAtTheTargetKeepsNormalSpeed) {
  ToLivePlayingAt(14000);
  Advance(250);
  Advance(250);
  EXPECT_EQ(PortRate(), 1.0);
  EXPECT_EQ(CatchUpRate(), 1.0);
  EXPECT_TRUE(SeeksAfterJoin().empty());
}

TEST_F(LiveCatchUpTest, APlayheadBehindTheTargetSpeedsUpInsideTheBand) {
  ToLivePlayingAt(10000);
  Advance(250);
  EXPECT_NEAR(PortRate(), 1.03, 1e-9);
  EXPECT_NEAR(CatchUpRate(), 1.03, 1e-9);
  EXPECT_EQ(AppRate(), 1.0);
  EXPECT_TRUE(SeeksAfterJoin().empty());
}

TEST_F(LiveCatchUpTest, ThePortRateRangeNarrowsTheCatchUpBand) {
  port_.SetPlaybackRates({.minimum = 0.99, .maximum = 1.01, .step = 0.0});
  ToLivePlayingAt(10000);
  Advance(250);
  EXPECT_NEAR(PortRate(), 1.01, 1e-9);
  ToLivePlayingAt(18000);
  Advance(250);
  EXPECT_NEAR(PortRate(), 0.99, 1e-9);
}

TEST_F(LiveCatchUpTest, TheCatchUpRateIsAWholeMultipleOfThePortStep) {
  port_.SetPlaybackRates({.minimum = 0.25, .maximum = 4.0, .step = 0.02});
  ToLivePlayingAt(10000);
  Advance(250);
  EXPECT_NEAR(PortRate(), 1.02, 1e-9);
  ToLivePlayingAt(18000);
  Advance(250);
  EXPECT_NEAR(PortRate(), 0.98, 1e-9);
}

TEST_F(LiveCatchUpTest, APortWithoutRateControlOnlySeeksToLive) {
  port_.SetPlaybackRates({.minimum = 1.0, .maximum = 1.0, .step = 0.0});
  ToLivePlayingAt(10000);
  Advance(250);
  EXPECT_EQ(PortRate(), 1.0);
  EXPECT_EQ(CatchUpRate(), 1.0);
  EXPECT_TRUE(SeeksAfterJoin().empty());
  ToLivePlayingAt(6000);
  Advance(250);
  EXPECT_EQ(SeeksAfterJoin(),
            std::vector<MediaTime>{MediaTime::FromSeconds(14)});
}

TEST_F(LiveCatchUpTest, AnUnusableRateDeclarationCountsAsNoRateControl) {
  port_.SetPlaybackRates({.minimum = 2.0, .maximum = 4.0, .step = 0.0});
  ToLivePlayingAt(10000);
  Advance(250);
  EXPECT_EQ(PortRate(), 1.0);
  EXPECT_EQ(CatchUpRate(), 1.0);
}

TEST_F(LiveCatchUpTest, APlayheadAheadOfTheTargetSlowsDownInsideTheBand) {
  ToLivePlayingAt(18000);
  Advance(250);
  EXPECT_NEAR(PortRate(), 0.97, 1e-9);
  EXPECT_EQ(AppRate(), 1.0);
}

TEST_F(LiveCatchUpTest, TheCatchUpRateMultipliesTheAppRateOnlyAtNormalSpeed) {
  ToLivePlayingAt(10000);
  Advance(250);
  ASSERT_NEAR(PortRate(), 1.03, 1e-9);
  Do([this] { EXPECT_TRUE(machine_->SetPlaybackRate(2.0).ok()); });
  EXPECT_EQ(PortRate(), 2.0);
  EXPECT_EQ(CatchUpRate(), 1.0);
  Advance(250);
  Advance(250);
  EXPECT_EQ(PortRate(), 2.0);
  Do([this] { EXPECT_TRUE(machine_->SetPlaybackRate(1.0).ok()); });
  Advance(250);
  EXPECT_NEAR(PortRate(), 1.03, 1e-9);
}

TEST_F(LiveCatchUpTest, AHeldCatchUpKeepsNormalSpeedUntilReleased) {
  ToLivePlayingAt(10000);
  Advance(250);
  ASSERT_NEAR(PortRate(), 1.03, 1e-9);
  Do([this] { machine_->HoldLiveCatchUp(true); });
  EXPECT_EQ(PortRate(), 1.0);
  EXPECT_EQ(CatchUpRate(), 1.0);
  Advance(250);
  Advance(250);
  EXPECT_EQ(PortRate(), 1.0);
  Do([this] { machine_->HoldLiveCatchUp(false); });
  Advance(250);
  EXPECT_NEAR(PortRate(), 1.03, 1e-9);
}

TEST_F(LiveCatchUpTest, AHeldCatchUpDoesNotSeekToTheLivePosition) {
  ToLivePlayingAt(14000);
  Do([this] { machine_->HoldLiveCatchUp(true); });
  SetMediaTime(6000);
  Advance(250);
  Advance(250);
  EXPECT_TRUE(SeeksAfterJoin().empty());
  Do([this] { machine_->HoldLiveCatchUp(false); });
  Advance(250);
  ASSERT_FALSE(SeeksAfterJoin().empty());
}

TEST_F(LiveCatchUpTest, ANewLoadReleasesTheHold) {
  ToLivePlayingAt(10000);
  Do([this] { machine_->HoldLiveCatchUp(true); });
  ToLivePlayingAt(10000);
  Advance(250);
  EXPECT_NEAR(PortRate(), 1.03, 1e-9);
}

TEST_F(LiveCatchUpTest, ADriftBeyondTheMaximumSeeksToTheLivePosition) {
  ToLivePlayingAt(6000);
  Advance(250);
  ASSERT_FALSE(SeeksAfterJoin().empty());
  EXPECT_EQ(Fake()->Seeks().back(), MediaTime::FromSeconds(14));
  EXPECT_EQ(CatchUpRate(), 1.0);
  EXPECT_EQ(Count(Pull(), "seeking"), 1U);
}

class LiveEdgeRunTest : public LiveCatchUpTest {
 protected:
  void PlayForFiveMinutes(int64_t clock_per_mille) {
    constexpr int64_t kStepMs = 250;
    constexpr int64_t kSegmentMs = 2000;
    constexpr int64_t kEdgeTickMs = 2040;
    constexpr int64_t kWindowMs = 20000;
    constexpr int64_t kRunMs = 300000;
    ToLivePlayingAt(14000);
    const auto samples_per_segment =
        static_cast<size_t>(kSegmentMs / source_->sample_ms);
    Feed(1, samples_per_segment + (samples_per_segment / 2));
    double playhead_ms = 14000.0;
    int64_t next_edge_tick_ms = kEdgeTickMs;
    for (int64_t now_ms = kStepMs; now_ms <= kRunMs; now_ms += kStepMs) {
      playhead_ms +=
          static_cast<double>(kStepMs * clock_per_mille) * PortRate() / 1000.0;
      SetMediaTime(std::llround(playhead_ms));
      if (now_ms % kSegmentMs == 0) {
        Feed(1, samples_per_segment);
      }
      if (now_ms >= next_edge_tick_ms) {
        next_edge_tick_ms += kEdgeTickMs;
        const int64_t edge_ms =
            kWindowMs + ((now_ms / kSegmentMs) * kSegmentMs);
        LiveTimeline timeline =
            Window((edge_ms - kWindowMs) / 1000, edge_ms / 1000);
        timeline.max_latency = penumbra::TimeDelta::FromSeconds(10);
        PublishLive(timeline);
      }
      env_.FastForwardBy(absl::Milliseconds(kStepMs));
      Pull();
      if (!SeeksAfterJoin().empty()) {
        return;
      }
    }
  }
};

TEST_F(LiveEdgeRunTest, ARealTimePortClockPlaysForMinutesWithoutASeek) {
  PlayForFiveMinutes(1000);
  EXPECT_TRUE(SeeksAfterJoin().empty());
}

TEST_F(LiveEdgeRunTest, APortClockNinePercentSlowOutrunsTheCatchUpAndSeeks) {
  PlayForFiveMinutes(910);
  EXPECT_FALSE(SeeksAfterJoin().empty());
}

TEST_F(LiveCatchUpTest, ASeekToTheLiveEdgeIsNotRepeatedWithinTheCooldown) {
  ToLivePlayingAt(6000);
  Advance(250);
  ASSERT_EQ(SeeksAfterJoin().size(), 1U);
  SetMediaTime(6000);
  PortState(PlayerState::kPresenting);
  Advance(250);
  Advance(250);
  EXPECT_EQ(SeeksAfterJoin().size(), 1U);
}

TEST_F(LiveCatchUpTest, TheAppSeekingAwayStopsTheCatchUp) {
  ToLivePlayingAt(14000);
  Seek(2000);
  DeliverAndReady();
  Pull();
  SetMediaTime(2000);
  PortState(PlayerState::kPresenting);
  const size_t seeks = SeeksAfterJoin().size();
  Advance(250);
  Advance(250);
  EXPECT_EQ(SeeksAfterJoin().size(), seeks);
  EXPECT_EQ(CatchUpRate(), 1.0);
  EXPECT_EQ(PortRate(), 1.0);
}

TEST_F(LiveCatchUpTest,
       PausingStopsTheCatchUpAndResumingNearTheEdgeRestartsIt) {
  ToLivePlayingAt(10000);
  Advance(250);
  ASSERT_NEAR(PortRate(), 1.03, 1e-9);
  Pause();
  EXPECT_EQ(CatchUpRate(), 1.0);
  StartPlayback();
  PortState(PlayerState::kPresenting);
  Advance(250);
  EXPECT_NEAR(PortRate(), 1.03, 1e-9);
}

TEST_F(LiveCatchUpTest, APausedViewerFarBehindIsNotPulledBackToLive) {
  ToLivePlayingAt(14000);
  Pause();
  SetMediaTime(2000);
  StartPlayback();
  PortState(PlayerState::kPresenting);
  const size_t seeks = SeeksAfterJoin().size();
  Advance(250);
  Advance(250);
  EXPECT_EQ(SeeksAfterJoin().size(), seeks);
  EXPECT_EQ(CatchUpRate(), 1.0);
}

TEST_F(LiveCatchUpTest, SeekToLiveFollowsTheLiveEdgeAgain) {
  ToLivePlayingAt(14000);
  Seek(2000);
  DeliverAndReady();
  Pull();
  SetMediaTime(2000);
  PortState(PlayerState::kPresenting);
  Advance(250);
  ASSERT_EQ(CatchUpRate(), 1.0);
  Do([this] { EXPECT_TRUE(machine_->SeekToLive().ok()); });
  DeliverAndReady();
  SetMediaTime(10000);
  PortState(PlayerState::kPresenting);
  Advance(250);
  EXPECT_NEAR(PortRate(), 1.03, 1e-9);
}

TEST_F(LiveCatchUpTest, ARefusedAppRateChangeKeepsTheCatchUpRate) {
  ToLivePlayingAt(10000);
  Advance(250);
  ASSERT_NEAR(PortRate(), 1.03, 1e-9);
  Fake()->FailNextRate(absl::UnavailableError("no double speed"));
  Do([this] { EXPECT_FALSE(machine_->SetPlaybackRate(2.0).ok()); });
  EXPECT_EQ(AppRate(), 1.0);
  EXPECT_NEAR(CatchUpRate(), 1.03, 1e-9);
  EXPECT_NEAR(PortRate(), 1.03, 1e-9);
}

TEST_F(LiveCatchUpTest,
       APortThatRefusesTheCatchUpRateKeepsPlayingAtNormalSpeed) {
  ToLivePlayingAt(10000);
  Fake()->FailNextRate(absl::UnavailableError("no fractional rates"));
  Advance(250);
  Advance(250);
  Advance(250);
  EXPECT_EQ(PortRate(), 1.0);
  EXPECT_EQ(CatchUpRate(), 1.0);
  Do([this] { EXPECT_FALSE(machine_->GetError().has_value()); });
}

TEST_F(LiveCatchUpTest, ARebufferRaisesTheTargetLatency) {
  ToLivePlayingAt(14000);
  Advance(250);
  Stall();
  Do([this] { source_->Release(); });
  PortState(PlayerState::kReady);
  PublishLive(Window(2, 22));
  SetMediaTime(16000);
  PortState(PlayerState::kPresenting);
  Advance(250);
  EXPECT_LT(PortRate(), 1.0);
  EXPECT_GE(PortRate(), 0.97);
}

TEST_F(LiveCatchUpTest, TheEdgeEstimateGrowsBetweenPublishedSteps) {
  ToLivePlayingAt(14000);
  Advance(250);
  ASSERT_EQ(PortRate(), 1.0);
  for (int i = 0; i < 7; ++i) {
    Advance(250);
  }
  EXPECT_EQ(PortRate(), 1.0);
  EXPECT_TRUE(SeeksAfterJoin().empty());
}

class LiveClockPositionTest : public LiveCatchUpTest {
 protected:
  static LiveTimeline EarlyWindow(int64_t edge_ms, int64_t clock_ms) {
    LiveTimeline timeline = Window(0, 0);
    timeline.edge = MediaTime::FromMilliseconds(edge_ms);
    timeline.clock_position = MediaTime::FromMilliseconds(clock_ms);
    return timeline;
  }

  void ToEarlyLivePlayingAt(int64_t position_ms) {
    config_.on_metric = [this](const observability::MetricsEvent& event) {
      if (const auto* sample =
              std::get_if<observability::LiveLatencySample>(&event)) {
        latencies_.push_back(sample->latency_ms);
      }
    };
    LoadLive();
    source_->description.live = EarlyWindow(20000, 18200);
    source_->description.start_position =
        MediaTime::FromMilliseconds(position_ms);
    source_->first_sample_ms = position_ms;
    Open();
    Preroll();
    Pull();
    StartPlayback();
    PortState(PlayerState::kPresenting);
    SetMediaTime(position_ms);
    Tick();
    Pull();
    latencies_.clear();
  }

  std::vector<std::int64_t> latencies_;
};

TEST_F(LiveClockPositionTest, TheTargetIsHeldBehindTheClockAndNotTheEdge) {
  ToEarlyLivePlayingAt(12200);
  for (int i = 0; i < 6; ++i) {
    Advance(250);
  }
  EXPECT_EQ(PortRate(), 1.0);
  EXPECT_EQ(CatchUpRate(), 1.0);
  EXPECT_TRUE(SeeksAfterJoin().empty());
  ASSERT_FALSE(latencies_.empty());
  for (const std::int64_t latency : latencies_) {
    EXPECT_NEAR(static_cast<double>(latency), 6000.0, 250.0);
  }
}

TEST_F(LiveClockPositionTest, APlayheadTheTargetBehindTheEdgeSlowsDown) {
  ToEarlyLivePlayingAt(14000);
  Advance(250);
  EXPECT_NEAR(PortRate(), 0.97, 1e-9);
  EXPECT_TRUE(SeeksAfterJoin().empty());
  ASSERT_FALSE(latencies_.empty());
  EXPECT_NEAR(static_cast<double>(latencies_.back()), 4200.0, 250.0);
}

TEST_F(LiveClockPositionTest, EachPublishedClockRestartsTheEstimate) {
  ToEarlyLivePlayingAt(12200);
  for (int second = 1; second <= 4; ++second) {
    for (int i = 0; i < 4; ++i) {
      Advance(250);
    }
    const int64_t clock_ms = 18200 + (second * 1000);
    PublishLive(EarlyWindow(((clock_ms + 1800) / 2000) * 2000, clock_ms));
  }
  Advance(250);
  EXPECT_EQ(PortRate(), 1.0);
  EXPECT_TRUE(SeeksAfterJoin().empty());
  ASSERT_FALSE(latencies_.empty());
  for (const std::int64_t latency : latencies_) {
    EXPECT_NEAR(static_cast<double>(latency), 6000.0, 250.0);
  }
}

TEST_F(LiveClockPositionTest, TheLatenciesAndTheSeekToLiveUseTheClock) {
  ToEarlyLivePlayingAt(12200);
  Do([this] {
    EXPECT_EQ(machine_->TargetLatency(), penumbra::TimeDelta::FromSeconds(6));
    EXPECT_EQ(machine_->LiveLatency(), penumbra::TimeDelta::FromSeconds(6));
    EXPECT_TRUE(machine_->IsAtLiveEdge());
    EXPECT_TRUE(machine_->SeekToLive().ok());
  });
  EXPECT_EQ(Fake()->Seeks().back(), MediaTime::FromMilliseconds(12200));
  Do([this] {
    ASSERT_TRUE(machine_->GetSeekableRange().has_value());
    EXPECT_EQ(machine_->GetSeekableRange()->start, MediaTime::Zero());
    EXPECT_EQ(machine_->GetSeekableRange()->end, MediaTime::FromSeconds(20));
  });
}

TEST_F(LiveClockPositionTest, ADriftBeyondTheMaximumSeeksBehindTheClock) {
  ToEarlyLivePlayingAt(4000);
  Advance(250);
  ASSERT_FALSE(SeeksAfterJoin().empty());
  EXPECT_EQ(Fake()->Seeks().back(), MediaTime::FromMilliseconds(12200));
}

class LiveCatchUpConvergenceTest : public LiveCatchUpTest,
                                   public testing::WithParamInterface<int64_t> {
 protected:
  std::optional<int64_t> latency_ms_;
};

TEST_P(LiveCatchUpConvergenceTest, ConvergesWhileTheLiveWindowMoves) {
  constexpr int64_t kSegmentMs = 2000;
  constexpr int64_t kTickMs = 250;
  constexpr int64_t kRunMs = 180000;
  constexpr int64_t kStableMs = 10000;
  constexpr int64_t kInitialEdgeSeconds = 20;
  constexpr int64_t kInitialEdgeMs = kInitialEdgeSeconds * 1000;
  constexpr int64_t kTargetMs = 6000;
  constexpr int64_t kToleranceMs = 100;
  config_.on_metric = [this](const observability::MetricsEvent& event) {
    if (const auto* sample =
            std::get_if<observability::LiveLatencySample>(&event)) {
      latency_ms_ = sample->latency_ms;
    }
  };
  const int64_t start_ms = GetParam();
  ToLivePlayingAt(start_ms);
  const auto samples_per_segment =
      static_cast<size_t>(kSegmentMs / source_->sample_ms);
  Feed(1, samples_per_segment + (samples_per_segment / 2));
  auto playhead_ms = static_cast<double>(start_ms);
  const auto advance_tick = [&] {
    playhead_ms += kTickMs * PortRate();
    SetMediaTime(std::llround(playhead_ms));
    env_.FastForwardBy(absl::Milliseconds(kTickMs));
  };
  for (int64_t elapsed_ms = 0; elapsed_ms < kRunMs; elapsed_ms += kTickMs) {
    SCOPED_TRACE(elapsed_ms);
    if (elapsed_ms > 0 && elapsed_ms % kSegmentMs == 0) {
      const int64_t start_s = elapsed_ms / 1000;
      PublishLive(Window(start_s, start_s + kInitialEdgeSeconds));
      Feed(1, samples_per_segment);
    }
    latency_ms_.reset();
    advance_tick();
    if (elapsed_ms == 0) {
      if (start_ms < kInitialEdgeMs - kTargetMs) {
        ASSERT_GT(PortRate(), 1.0);
      } else {
        ASSERT_LT(PortRate(), 1.0);
      }
    }
    EXPECT_GE(PortRate(), 0.97);
    EXPECT_LE(PortRate(), 1.03);
    EXPECT_EQ(Count(Pull(), "waiting"), 0U);
    if (elapsed_ms >= kRunMs - kStableMs) {
      ASSERT_TRUE(latency_ms_.has_value());
      EXPECT_NEAR(static_cast<double>(*latency_ms_), kTargetMs, kToleranceMs);
      EXPECT_EQ(PortRate(), 1.0);
    }
  }
  EXPECT_TRUE(SeeksAfterJoin().empty());
  const auto final_edge_ms = static_cast<double>(kInitialEdgeMs + kRunMs);
  EXPECT_NEAR(final_edge_ms - playhead_ms, kTargetMs, kToleranceMs);
}

INSTANTIATE_TEST_SUITE_P(StartsOffTarget, LiveCatchUpConvergenceTest,
                         testing::Values(12000, 16000));

TEST_F(LiveCatchUpTest, AMachineWithoutAClockNeverChangesTheRate) {
  config_.clock = nullptr;
  ToLivePlayingAt(10000);
  Advance(250);
  Advance(250);
  EXPECT_EQ(PortRate(), 1.0);
  EXPECT_TRUE(SeeksAfterJoin().empty());
}

TEST_F(LiveCatchUpTest, ALiveStreamThatBecomesFiniteReleasesTheCatchUpRate) {
  ToLivePlayingAt(10000);
  Advance(250);
  ASSERT_NEAR(PortRate(), 1.03, 1e-9);
  PublishLive(std::nullopt);
  EXPECT_EQ(PortRate(), 1.0);
  EXPECT_EQ(CatchUpRate(), 1.0);
}

TEST_F(LiveCatchUpTest, TheLatencyBoundsAreReportedOnceUntilTheyChange) {
  std::vector<observability::LiveLatencyBounds> bounds;
  config_.on_metric = [&](const observability::MetricsEvent& event) {
    if (const auto* update =
            std::get_if<observability::LiveLatencyBounds>(&event)) {
      bounds.push_back(*update);
    }
  };
  ToLivePlayingAt(14000);
  Advance(250);
  Advance(250);
  ASSERT_EQ(bounds.size(), 1U);
  EXPECT_EQ(bounds.front().target_ms, 6000);
  EXPECT_EQ(bounds.front().min_ms, 3000);
  EXPECT_EQ(bounds.front().max_ms, 12000);
  LiveTimeline changed = Window(0, 22);
  PublishLive(changed);
  EXPECT_EQ(bounds.size(), 1U);
  changed.target_latency = penumbra::TimeDelta::FromSeconds(8);
  PublishLive(changed);
  ASSERT_EQ(bounds.size(), 2U);
  EXPECT_EQ(bounds.back().target_ms, 8000);
  PublishLive(std::nullopt);
  ASSERT_EQ(bounds.size(), 3U);
  EXPECT_EQ(bounds.back().target_ms, 0);
  EXPECT_EQ(bounds.back().min_ms, 0);
  EXPECT_EQ(bounds.back().max_ms, 0);
}

TEST_F(LiveCatchUpTest, TheLatencyBoundsAreClearedWhenAnotherSourceLoads) {
  std::vector<observability::LiveLatencyBounds> bounds;
  config_.on_metric = [&](const observability::MetricsEvent& event) {
    if (const auto* update =
            std::get_if<observability::LiveLatencyBounds>(&event)) {
      bounds.push_back(*update);
    }
  };
  ToLivePlayingAt(14000);
  ASSERT_EQ(bounds.size(), 1U);
  Load();
  ASSERT_EQ(bounds.size(), 2U);
  EXPECT_EQ(bounds.back().target_ms, 0);
}

TEST_F(LiveCatchUpTest, EachTickReportsTheDistanceToTheLiveEdge) {
  std::vector<std::int64_t> latencies;
  config_.on_metric = [&](const observability::MetricsEvent& event) {
    if (const auto* sample =
            std::get_if<observability::LiveLatencySample>(&event)) {
      latencies.push_back(sample->latency_ms);
    }
  };
  ToLivePlayingAt(14000);
  latencies.clear();
  Advance(250);
  ASSERT_FALSE(latencies.empty());
  EXPECT_NEAR(static_cast<double>(latencies.back()), 6000.0, 600.0);
}

class TransportStatisticsTest : public LiveCatchUpTest {
 protected:
  TransportStatisticsTest() {
    config_.on_metric = [this](const observability::MetricsEvent& event) {
      if (const auto* sample =
              std::get_if<observability::TransportStatisticsSample>(&event)) {
        samples_.push_back(sample->statistics);
      }
    };
  }

  static penumbra::TransportStatistics Figures(int64_t lost) {
    return {.packets_received = 900,
            .packets_lost = lost,
            .packets_dropped = 1,
            .packets_retransmitted = 6,
            .round_trip_ms = 18.5,
            .latency_ms = 120};
  }

  std::vector<std::optional<penumbra::TransportStatistics>> samples_;
};

TEST_F(TransportStatisticsTest, EachTickReportsTheSourceTransportFigures) {
  ToLivePlayingAt(14000);
  Do([this] { source_->transport_statistics = Figures(4); });
  Advance(250);
  ASSERT_FALSE(samples_.empty());
  ASSERT_TRUE(samples_.back().has_value());
  EXPECT_EQ(samples_.back()->packets_lost, 4);
  EXPECT_EQ(samples_.back()->round_trip_ms, 18.5);
  Do([this] { source_->transport_statistics = Figures(9); });
  Advance(250);
  ASSERT_TRUE(samples_.back().has_value());
  EXPECT_EQ(samples_.back()->packets_lost, 9);
}

TEST_F(TransportStatisticsTest, SourcesWithoutTransportFiguresReportNothing) {
  ToLivePlayingAt(14000);
  Advance(250);
  Advance(250);
  EXPECT_TRUE(samples_.empty());
}

TEST_F(TransportStatisticsTest, TheFiguresAreClearedWhenAnotherSourceLoads) {
  ToLivePlayingAt(14000);
  Do([this] { source_->transport_statistics = Figures(4); });
  Advance(250);
  ASSERT_FALSE(samples_.empty());
  Load();
  ASSERT_FALSE(samples_.empty());
  EXPECT_FALSE(samples_.back().has_value());
}

class QoeTest : public MachineTest {
 protected:
  QoeTest() {
    config_.clock = &env_.clock();
    config_.on_metric = [this](const observability::MetricsEvent& event) {
      if (const auto* start =
              std::get_if<observability::PlaybackStart>(&event)) {
        starts_.push_back(start->initial_startup_time_ms);
      } else if (const auto* stall =
                     std::get_if<observability::PlaybackStall>(&event)) {
        stalls_.push_back(stall->stall_duration_ms);
      } else if (const auto* failed =
                     std::get_if<observability::PlaybackFailed>(&event)) {
        failures_.push_back(failed->during_startup);
      } else if (const auto* ended =
                     std::get_if<observability::PlaybackSessionEnded>(&event)) {
        sessions_.push_back(ended->watched_time_ms);
      }
    };
  }

  std::vector<std::int64_t> starts_;
  std::vector<std::int64_t> stalls_;
  std::vector<bool> failures_;
  std::vector<std::int64_t> sessions_;
};

TEST_F(QoeTest, StartupRunsFromThePlayRequestToTheFirstPlayingState) {
  Create();
  Load();
  env_.FastForwardBy(absl::Milliseconds(900));
  Open();
  StartPlayback();
  env_.FastForwardBy(absl::Milliseconds(400));
  EXPECT_TRUE(starts_.empty());
  Preroll();
  EXPECT_EQ(starts_, (std::vector<std::int64_t>{400}));
  PortState(PlayerState::kPresenting);
  EXPECT_EQ(starts_.size(), 1U);
  EXPECT_TRUE(sessions_.empty());
}

TEST_F(QoeTest, LoadingWithoutPlayingReportsNothing) {
  ToReady();
  env_.FastForwardBy(absl::Seconds(2));
  Load();
  EXPECT_TRUE(starts_.empty());
  EXPECT_TRUE(sessions_.empty());
  EXPECT_TRUE(failures_.empty());
}

TEST_F(QoeTest, AStarvedPortIsAStallThatEndsWhenPlaybackResumes) {
  ToPlaying();
  env_.FastForwardBy(absl::Milliseconds(1500));
  PortState(PlayerState::kStarved);
  ASSERT_EQ(machine_->GetState(), S::kBuffering);
  env_.FastForwardBy(absl::Milliseconds(700));
  Feed(1);
  PortState(PlayerState::kReady);
  ASSERT_EQ(machine_->GetState(), S::kPlaying);
  EXPECT_EQ(stalls_, (std::vector<std::int64_t>{700}));
  env_.FastForwardBy(absl::Milliseconds(300));
  Load();
  EXPECT_EQ(sessions_, (std::vector<std::int64_t>{1800}));
}

TEST_F(QoeTest, ASeekDuringPlaybackIsNotAStall) {
  ToPlaying();
  env_.FastForwardBy(absl::Milliseconds(500));
  Seek(100);
  ASSERT_EQ(machine_->GetState(), S::kSeeking);
  env_.FastForwardBy(absl::Milliseconds(600));
  Preroll();
  ASSERT_EQ(machine_->GetState(), S::kPlaying);
  EXPECT_TRUE(stalls_.empty());
  Load();
  EXPECT_EQ(sessions_, (std::vector<std::int64_t>{500}));
}

TEST_F(QoeTest, SeekingOutOfAStallAbandonsIt) {
  ToPlaying();
  PortState(PlayerState::kStarved);
  env_.FastForwardBy(absl::Milliseconds(800));
  Seek(100);
  Preroll();
  ASSERT_EQ(machine_->GetState(), S::kPlaying);
  EXPECT_TRUE(stalls_.empty());
}

TEST_F(QoeTest, PausingDuringAStallReportsTheStallSoFar) {
  ToPlaying();
  PortState(PlayerState::kStarved);
  env_.FastForwardBy(absl::Milliseconds(250));
  Pause();
  Pull();
  PortState(PlayerState::kReady);
  ASSERT_EQ(machine_->GetState(), S::kPaused);
  EXPECT_EQ(stalls_, (std::vector<std::int64_t>{250}));
}

TEST_F(QoeTest, PausedTimeIsNotWatchedTime) {
  ToPlaying();
  env_.FastForwardBy(absl::Milliseconds(400));
  Pause();
  env_.FastForwardBy(absl::Seconds(5));
  StartPlayback();
  env_.FastForwardBy(absl::Milliseconds(600));
  Load();
  EXPECT_EQ(sessions_, (std::vector<std::int64_t>{1000}));
  EXPECT_EQ(starts_.size(), 1U);
}

TEST_F(QoeTest, ReachingTheEndClosesTheSessionAndAReplayOpensAnother) {
  ToEnded();
  ASSERT_EQ(machine_->GetState(), S::kEnded);
  ASSERT_EQ(sessions_.size(), 1U);
  ASSERT_EQ(starts_.size(), 1U);
  StartPlayback();
  Preroll();
  Feed(1);
  PortState(PlayerState::kPresenting);
  EXPECT_EQ(starts_.size(), 2U);
}

TEST_F(QoeTest, AFailureBeforePlaybackStartsIsAStartupFailure) {
  Create();
  Load();
  StartPlayback();
  env_.FastForwardBy(absl::Milliseconds(120));
  Do([this] {
    source_->FailOpen(Detail(base::ErrorCode::kNetworkRequestFailed));
  });
  EXPECT_EQ(failures_, (std::vector<bool>{true}));
  EXPECT_EQ(sessions_, (std::vector<std::int64_t>{0}));
  EXPECT_TRUE(starts_.empty());
}

TEST_F(QoeTest, AFailureWithoutAPlayRequestStillCountsAsAFailedSession) {
  Reach(S::kError);
  EXPECT_EQ(failures_, (std::vector<bool>{true}));
  EXPECT_EQ(sessions_, (std::vector<std::int64_t>{0}));
}

TEST_F(QoeTest, PlayingAfterAFatalErrorDoesNotOpenAnotherSession) {
  ToReady();
  Do([this] {
    ASSERT_TRUE(
        Fake()
            ->ReportError({.status = absl::InternalError("decoder"),
                           .category = penumbra::PortErrorCategory::kDecode,
                           .recovery = penumbra::RecoveryHint::kFatal})
            .ok());
  });
  ASSERT_EQ(machine_->GetState(), S::kError);
  ASSERT_EQ(sessions_.size(), 1U);
  StartPlayback();
  Load();
  EXPECT_EQ(sessions_.size(), 1U);
  EXPECT_EQ(failures_.size(), 1U);
}

TEST_F(QoeTest, ShuttingDownClosesTheOpenSession) {
  ToPlaying();
  env_.FastForwardBy(absl::Milliseconds(350));
  Do([this] { machine_->Shutdown(); });
  EXPECT_EQ(sessions_, (std::vector<std::int64_t>{350}));
}

TEST(TrackSwitchConfigTest, TheVideoLeadIsValidated) {
  PlaybackStateMachine::Config config;
  EXPECT_TRUE(PlaybackStateMachine::ValidateConfig(config).ok());
  EXPECT_EQ(config.track_switch_video_lead_ms, 1000);
  config.track_switch_video_lead_ms = 0;
  EXPECT_TRUE(PlaybackStateMachine::ValidateConfig(config).ok());
  config.track_switch_video_lead_ms = 60000;
  EXPECT_TRUE(PlaybackStateMachine::ValidateConfig(config).ok());
  config.track_switch_video_lead_ms = -1;
  EXPECT_FALSE(PlaybackStateMachine::ValidateConfig(config).ok());
  config.track_switch_video_lead_ms = 60001;
  EXPECT_FALSE(PlaybackStateMachine::ValidateConfig(config).ok());
}

}
}
