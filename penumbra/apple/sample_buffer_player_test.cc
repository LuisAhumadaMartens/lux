#include "penumbra/apple/sample_buffer_player.h"

#include <CoreFoundation/CFArray.h>
#include <CoreFoundation/CFBase.h>
#include <CoreFoundation/CFDictionary.h>
#include <CoreFoundation/CFNumber.h>
#include <CoreMedia/CMSampleBuffer.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <fstream>
#include <functional>
#include <ios>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <queue>
#include <random>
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
#include "penumbra/apple/audio_session_attachment.h"
#include "penumbra/apple/audio_session_controller.h"
#include "penumbra/apple/core_media_convert.h"
#include "penumbra/apple/sample_buffer_session.h"
#include "penumbra/apple/sample_buffer_video_feed.h"
#include "penumbra/interface/callback_dispatcher.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/encryption_info.h"
#include "penumbra/interface/interface.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/interface/task_runner.h"
#include "test_support.h"
#include "umbra/demux/mp4_demuxer.h"

namespace penumbra::apple {
namespace {

constexpr uint32_t kVideo = 1;
constexpr uint32_t kAudio = 2;

struct Clip {
  StreamInfo info;
  std::vector<EncodedSample> samples;
};

Clip LoadClip(const std::string& name, StreamType type) {
  std::ifstream file(std::string(LUX_DECODE_FIXTURE_DIR) + "/" + name,
                     std::ios::binary);
  EXPECT_TRUE(file.is_open()) << name;
  const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(file)),
                                   std::istreambuf_iterator<char>());
  umbra::demux::test::RecordingOutput output;
  umbra::demux::Mp4Demuxer demuxer(output);
  const auto result = umbra::demux::test::DriveBytes(demuxer, bytes, 4096);
  EXPECT_TRUE(result.status.ok()) << result.status;
  Clip clip;
  for (const StreamInfo& stream : output.streams) {
    if (stream.type() == type) {
      clip.info = stream;
      clip.samples = output.SamplesOf(stream.track_id);
      break;
    }
  }
  EXPECT_FALSE(clip.samples.empty()) << name;
  return clip;
}

MediaTime StartOf(const EncodedSample& sample) {
  return ToMediaTime(sample.pts, Rounding::kNearest)
      .value_or(MediaTime::Unknown());
}

MediaTime EndOf(const EncodedSample& sample) {
  return StartOf(sample) + ToTimeDelta(sample.duration, Rounding::kNearest)
                               .value_or(TimeDelta::Zero());
}

MediaTime LastEnd(const Clip& clip) {
  MediaTime last = MediaTime::Zero();
  for (const EncodedSample& sample : clip.samples) {
    last = std::max(last, EndOf(sample));
  }
  return last;
}

class ManualRunner final : public ControlTaskRunner {
 public:
  absl::Status PostTask(Task task, absl::Duration delay) override {
    if (reject) {
      return absl::UnavailableError("runner is stopped");
    }
    if (delay > absl::ZeroDuration()) {
      delayed_.push_back(std::move(task));
    } else {
      tasks_.push_back(std::move(task));
    }
    return absl::OkStatus();
  }
  [[nodiscard]] bool RunsTasksInCurrentSequence() const override {
    return true;
  }
  void RunPending() {
    while (!tasks_.empty()) {
      Task task = std::move(tasks_.front());
      tasks_.pop_front();
      std::move(task)();
    }
  }
  void FireDelayed() {
    std::deque<Task> due = std::move(delayed_);
    delayed_.clear();
    for (Task& task : due) {
      std::move(task)();
    }
    RunPending();
  }

  bool reject = false;

 private:
  std::deque<Task> tasks_;
  std::deque<Task> delayed_;
};

class Recorder final : public PlayerCallbacks {
 public:
  absl::Status OnEvent(PlayerEvent event) override {
    outside_scope = outside_scope || !CallbackScope::IsActive();
    events.push_back(std::move(event));
    return absl::OkStatus();
  }

  [[nodiscard]] std::vector<PlayerState> States(
      std::optional<uint32_t> track = std::nullopt) const {
    std::vector<PlayerState> states;
    for (const PlayerEvent& event : events) {
      if (const auto* state = std::get_if<StateChanged>(&event.detail);
          state != nullptr && state->track_id == track) {
        states.push_back(state->state);
      }
    }
    return states;
  }

  [[nodiscard]] std::vector<NeedsData> Grants(uint32_t track) const {
    std::vector<NeedsData> grants;
    for (const PlayerEvent& event : events) {
      if (const auto* needs = std::get_if<NeedsData>(&event.detail);
          needs != nullptr && needs->track_id == track) {
        grants.push_back(*needs);
      }
    }
    return grants;
  }

  [[nodiscard]] std::vector<PortError> Errors() const {
    std::vector<PortError> errors;
    for (const PlayerEvent& event : events) {
      if (const auto* error = std::get_if<PortError>(&event.detail)) {
        errors.push_back(*error);
      }
    }
    return errors;
  }

  std::vector<PlayerEvent> events;
  bool outside_scope = false;
};

class FakeVideo final : public SampleBufferVideoRenderer {
 public:
  void Enqueue(CMSampleBufferRef buffer) override {
    CFRetain(buffer);
    enqueued.emplace_back(buffer);
    if (capacity > 0) {
      --capacity;
    }
  }
  [[nodiscard]] bool ReadyForMoreMediaData() const override {
    return capacity != 0;
  }
  [[nodiscard]] absl::Status Status() const override { return status; }
  [[nodiscard]] bool RequiresFlushToResumeDecoding() const override {
    return requires_flush;
  }
  [[nodiscard]] bool CanResumeDecoding() const override { return can_resume; }
  void Flush() override {
    ++flushes;
    enqueued.clear();
    requires_flush = false;
    status = absl::OkStatus();
  }

  std::vector<SampleBuffer> enqueued;
  int64_t capacity = -1;
  bool requires_flush = false;
  bool can_resume = true;
  absl::Status status;
  int flushes = 0;
};

class FakeAudio final : public SampleBufferAudioRenderer {
 public:
  absl::Status Enqueue(CMSampleBufferRef buffer) override {
    CFRetain(buffer);
    enqueued.emplace_back(buffer);
    if (capacity > 0) {
      --capacity;
    }
    return absl::OkStatus();
  }
  [[nodiscard]] bool ReadyForMoreMediaData() const override {
    return capacity != 0;
  }
  [[nodiscard]] absl::Status Status() const override { return status; }
  void Flush() override {
    ++flushes;
    enqueued.clear();
  }
  void SetVolume(double value) override { volume = value; }
  void SetMuted(bool value) override { muted = value; }

  std::vector<SampleBuffer> enqueued;
  int64_t capacity = -1;
  absl::Status status;
  int flushes = 0;
  double volume = 1.0;
  bool muted = false;
};

class FakeSession final : public SampleBufferSession {
 public:
  FakeSession(bool has_video, bool has_audio)
      : has_video_(has_video), has_audio_(has_audio) {}

  SampleBufferVideoRenderer* Video() override {
    return has_video_ ? &video : nullptr;
  }
  SampleBufferAudioRenderer* Audio() override {
    return has_audio_ ? &audio : nullptr;
  }
  absl::Status Start(MediaTime at, double new_rate, bool pitch) override {
    running = true;
    now = at;
    rate = new_rate;
    preserves_pitch = pitch;
    ++starts;
    return start_status;
  }
  absl::Status SetRate(double new_rate, bool pitch) override {
    rate = new_rate;
    preserves_pitch = pitch;
    ++rate_changes;
    return absl::OkStatus();
  }
  void Hold(MediaTime at) override {
    running = false;
    now = at;
    rate = 0.0;
    holds.push_back(at);
  }
  [[nodiscard]] MediaTime Now() const override { return now; }
  void WakeWhenReady(StreamType type, std::function<void()> wake) override {
    (type == StreamType::kAudio ? audio_wake : video_wake) = std::move(wake);
  }
  void WakeAt(MediaTime time, std::function<void()> wake) override {
    end_time = time;
    end_wake = std::move(wake);
  }
  void WatchDecodingResumption(std::function<void()> wake) override {
    resumption_wake = std::move(wake);
  }
  void CancelWakes() override {
    audio_wake = nullptr;
    video_wake = nullptr;
    end_wake = nullptr;
    ++cancels;
  }
  [[nodiscard]] CFTypeRef DisplayLayer() const override { return nullptr; }

  static void Fire(std::function<void()>& wake) {
    const std::function<void()> taken = std::move(wake);
    wake = nullptr;
    if (taken) {
      taken();
    }
  }

  FakeVideo video;
  FakeAudio audio;
  MediaTime now = MediaTime::Zero();
  double rate = 0.0;
  bool running = false;
  bool preserves_pitch = true;
  int starts = 0;
  int rate_changes = 0;
  int cancels = 0;
  absl::Status start_status;
  std::vector<MediaTime> holds;
  std::function<void()> video_wake;
  std::function<void()> audio_wake;
  std::function<void()> end_wake;
  std::function<void()> resumption_wake;
  MediaTime end_time = MediaTime::Unknown();

 private:
  bool has_video_;
  bool has_audio_;
};

OutputBounds Bounds(int32_t x, int32_t y, int32_t width, int32_t height,
                    int32_t z_order) {
  return {.x = x, .y = y, .width = width, .height = height, .z_order = z_order};
}

struct Fixture {
  explicit Fixture(bool with_audio = false, bool allow_preroll = false,
                   SampleBufferPlayerOptions options = {},
                   bool with_video = true,
                   const AudioSessionFactory& audio_session = nullptr,
                   const AudioSessionSettings& audio_settings = {},
                   std::optional<TimeDelta> enqueue_ahead = std::nullopt)
      : video(LoadClip("h264_high_bframes.mp4", StreamType::kVideo)),
        audio(with_audio ? LoadClip("aac_lc.m4a", StreamType::kAudio)
                         : Clip{}) {
    video.info.track_id = kVideo;
    audio.info.track_id = kAudio;
    for (EncodedSample& sample : video.samples) {
      sample.track_id = kVideo;
    }
    for (EncodedSample& sample : audio.samples) {
      sample.track_id = kAudio;
    }
    PlayerConfig config;
    config.allow_preroll = allow_preroll;
    config.audio_session = audio_settings;
    config.enqueue_ahead = enqueue_ahead;
    if (with_video) {
      config.streams.push_back({.info = video.info,
                                .encryption_scheme = std::nullopt,
                                .output_mode = OutputMode::kPunchOut});
    }
    if (with_audio) {
      config.streams.push_back({.info = audio.info,
                                .encryption_scheme = std::nullopt,
                                .output_mode = OutputMode::kPunchOut});
    }
    auto owned = std::make_unique<FakeSession>(with_video, with_audio);
    session = owned.get();
    auto created = CreateSampleBufferPlayer(config, recorder,
                                            {.session = std::move(owned),
                                             .control = runner,
                                             .options = options,
                                             .audio_session = audio_session});
    EXPECT_TRUE(created.ok()) << created.status();
    if (created.ok()) {
      player = *std::move(created);
    }
    runner->RunPending();
  }

  void Run() const { runner->RunPending(); }

  [[nodiscard]] size_t GrantMax(uint32_t track) const {
    const auto grants = recorder->Grants(track);
    return grants.empty() ? 0 : grants.back().max_samples;
  }

  absl::Status Write(uint32_t track, size_t from, size_t count,
                     SeekTicket ticket = 0) {
    const Clip& clip = track == kVideo ? video : audio;
    const size_t end = std::min(clip.samples.size(), from + count);
    absl::Status status = player->WriteSamples(
        ticket == 0 ? ticket_ : ticket, track,
        std::span<const EncodedSample>(clip.samples).subspan(from, end - from));
    Run();
    return status;
  }

  void Seek(MediaTime position) {
    ASSERT_TRUE(player->Seek(++ticket_, position).ok());
    Run();
  }

  std::shared_ptr<ManualRunner> runner = std::make_shared<ManualRunner>();
  std::shared_ptr<Recorder> recorder = std::make_shared<Recorder>();
  Clip video;
  Clip audio;
  FakeSession* session = nullptr;
  std::unique_ptr<Player> player;
  SeekTicket ticket_ = 1;
};

struct CreateHarness {
  CreateHarness()
      : video(LoadClip("h264_high_bframes.mp4", StreamType::kVideo)) {
    config.streams.push_back({.info = video.info,
                              .encryption_scheme = std::nullopt,
                              .output_mode = OutputMode::kPunchOut});
  }

  [[nodiscard]] absl::StatusOr<std::unique_ptr<Player>> Create(
      const PlayerConfig& candidate, std::shared_ptr<PlayerCallbacks> callbacks,
      bool with_audio_session = false) const {
    return CreateSampleBufferPlayer(
        candidate, std::move(callbacks),
        {.session = std::make_unique<FakeSession>(true, with_audio_session),
         .control = runner,
         .options = {},
         .audio_session = nullptr});
  }

  [[nodiscard]] absl::StatusCode Code(const PlayerConfig& candidate) const {
    return Create(candidate, recorder).status().code();
  }

  Clip video;
  PlayerConfig config;
  std::shared_ptr<ManualRunner> runner = std::make_shared<ManualRunner>();
  std::shared_ptr<Recorder> recorder = std::make_shared<Recorder>();
};

TEST(SampleBufferPlayerCreateTest, AcceptsAVideoStreamInPunchOutMode) {
  const CreateHarness harness;
  EXPECT_TRUE(harness.Create(harness.config, harness.recorder).ok());
}

TEST(SampleBufferPlayerCreateTest,
     RejectsAMissingDependencyOrASessionMismatch) {
  const CreateHarness harness;
  EXPECT_EQ(harness.Create(harness.config, nullptr).status().code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(
      harness.Create(harness.config, harness.recorder, true).status().code(),
      absl::StatusCode::kInvalidArgument);
}

TEST(SampleBufferPlayerCreateTest, RejectsABadContractValue) {
  const CreateHarness harness;
  PlayerConfig version = harness.config;
  version.api_version = kApiVersion + 1;
  EXPECT_EQ(harness.Code(version), absl::StatusCode::kInvalidArgument);
  PlayerConfig ticket = harness.config;
  ticket.initial_ticket = 0;
  EXPECT_EQ(harness.Code(ticket), absl::StatusCode::kInvalidArgument);
  const PlayerConfig empty;
  EXPECT_EQ(harness.Code(empty), absl::StatusCode::kInvalidArgument);
  PlayerConfig duplicate = harness.config;
  duplicate.streams.push_back(harness.config.streams[0]);
  EXPECT_EQ(harness.Code(duplicate), absl::StatusCode::kInvalidArgument);
}

TEST(SampleBufferPlayerCreateTest, ChoosesPunchOutWhenNoModeIsCommitted) {
  const CreateHarness harness;
  PlayerConfig uncommitted = harness.config;
  uncommitted.streams[0].output_mode = OutputMode::kTexture;
  EXPECT_EQ(harness.Code(uncommitted), absl::StatusCode::kOk);
}

TEST(SampleBufferPlayerCreateTest, RefusesWhatThePathCannotPresent) {
  const CreateHarness harness;
  PlayerConfig texture = harness.config;
  texture.output_mode = OutputMode::kPunchOut;
  texture.streams[0].output_mode = OutputMode::kTexture;
  EXPECT_EQ(harness.Code(texture), absl::StatusCode::kUnimplemented);
  PlayerConfig committed = harness.config;
  committed.output_mode = OutputMode::kTexture;
  EXPECT_EQ(harness.Code(committed), absl::StatusCode::kUnimplemented);
  PlayerConfig encrypted = harness.config;
  encrypted.streams[0].encryption_scheme = EncryptionScheme::kCenc;
  EXPECT_EQ(harness.Code(encrypted), absl::StatusCode::kUnimplemented);
  PlayerConfig fragments = harness.config;
  fragments.input_mode = InputMode::kFragments;
  EXPECT_EQ(harness.Code(fragments), absl::StatusCode::kUnimplemented);
  PlayerConfig unsupported = harness.config;
  unsupported.streams[0].info.codec = CodecId::kVp8;
  EXPECT_FALSE(harness.Create(unsupported, harness.recorder).ok());
}

TEST(SampleBufferPlayerCreateTest, AcceptsACommittedTextureModeWithoutVideo) {
  const CreateHarness harness;
  const Clip audio = LoadClip("aac_lc.m4a", StreamType::kAudio);
  PlayerConfig config;
  config.streams.push_back({.info = audio.info,
                            .encryption_scheme = std::nullopt,
                            .output_mode = OutputMode::kTexture});
  config.output_mode = OutputMode::kTexture;
  const auto player = CreateSampleBufferPlayer(
      config, harness.recorder,
      {.session = std::make_unique<FakeSession>(false, true),
       .control = harness.runner,
       .options = {},
       .audio_session = nullptr});
  EXPECT_TRUE(player.ok()) << player.status();
}

TEST(SampleBufferPlayerCreateTest, RefusesAnEnqueueAheadOutsideItsRange) {
  const CreateHarness harness;
  const auto create = [&harness](int milliseconds) {
    PlayerConfig config = harness.config;
    config.enqueue_ahead = TimeDelta::FromMilliseconds(milliseconds);
    return harness.Create(config, harness.recorder).status().code();
  };
  EXPECT_EQ(create(100), absl::StatusCode::kOk);
  EXPECT_EQ(create(5000), absl::StatusCode::kOk);
  EXPECT_EQ(create(99), absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(create(5001), absl::StatusCode::kInvalidArgument);
}

TEST(SampleBufferPlayerCreateTest, RejectsInvalidOptions) {
  const CreateHarness harness;
  const auto create = [&harness](const SampleBufferPlayerOptions& options) {
    return CreateSampleBufferPlayer(
        harness.config, harness.recorder,
        {.session = std::make_unique<FakeSession>(true, false),
         .control = harness.runner,
         .options = options,
         .audio_session = nullptr});
  };
  SampleBufferPlayerOptions options;
  EXPECT_TRUE(create(options).ok());
  options.enqueue_ahead = TimeDelta::FromMilliseconds(99);
  EXPECT_EQ(create(options).status().code(),
            absl::StatusCode::kInvalidArgument);
  options.enqueue_ahead = TimeDelta::FromMilliseconds(5001);
  EXPECT_EQ(create(options).status().code(),
            absl::StatusCode::kInvalidArgument);
  options = {};
  options.audio_preroll = TimeDelta::FromMilliseconds(-1);
  EXPECT_EQ(create(options).status().code(),
            absl::StatusCode::kInvalidArgument);
  options = {};
  options.video_samples_per_grant = 0;
  EXPECT_EQ(create(options).status().code(),
            absl::StatusCode::kInvalidArgument);
}

TEST(SampleBufferPlayerFlowTest, AsksForNothingBeforeThePlayerRuns) {
  const Fixture fixture;
  EXPECT_TRUE(fixture.recorder->events.empty());
  EXPECT_TRUE(fixture.session->holds.size() == 1);
}

TEST(SampleBufferPlayerFlowTest, PrerollingPlayerAsksForDataAtRateZero) {
  const Fixture fixture(false, true);
  EXPECT_GT(fixture.GrantMax(kVideo), 0U);
  EXPECT_TRUE(fixture.recorder->States().empty());
}

TEST(SampleBufferPlayerFlowTest, GrantsFollowTheRate) {
  Fixture fixture;
  ASSERT_TRUE(fixture.player->SetPlaybackRate(1.0).ok());
  fixture.Run();
  const std::vector<NeedsData> grants = fixture.recorder->Grants(kVideo);
  ASSERT_EQ(grants.size(), 1U);
  EXPECT_GE(grants[0].max_samples, 1U);
  EXPECT_LE(grants[0].max_samples,
            SampleBufferPlayerOptions{}.video_samples_per_grant);
}

TEST(SampleBufferPlayerFlowTest, WritesFollowTheGrantRules) {
  Fixture fixture;
  EXPECT_EQ(fixture.Write(kVideo, 0, 1).code(),
            absl::StatusCode::kFailedPrecondition);
  ASSERT_TRUE(fixture.player->SetPlaybackRate(1.0).ok());
  fixture.Run();
  const size_t grant = fixture.GrantMax(kVideo);
  EXPECT_EQ(fixture.Write(kVideo, 0, grant + 1).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(
      fixture.player->WriteSamples(fixture.ticket_ + 1, kVideo, {}).code(),
      absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(
      fixture.player
          ->WriteSamples(
              fixture.ticket_, 99,
              std::span<const EncodedSample>(fixture.video.samples).first(1))
          .code(),
      absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(fixture.player->WriteSamples(fixture.ticket_, kVideo, {}).code(),
            absl::StatusCode::kInvalidArgument);
  EncodedSample encrypted = fixture.video.samples[0];
  encrypted.encryption = EncryptionInfo{};
  EXPECT_EQ(fixture.player
                ->WriteSamples(fixture.ticket_, kVideo,
                               std::span<const EncodedSample>(&encrypted, 1))
                .code(),
            absl::StatusCode::kUnimplemented);
  const size_t grants = fixture.recorder->Grants(kVideo).size();
  ASSERT_TRUE(fixture.Write(kVideo, 0, 1).ok());
  EXPECT_EQ(fixture.session->video.enqueued.size(), 1U);
  EXPECT_EQ(fixture.recorder->Grants(kVideo).size(), grants + 1);
  ASSERT_TRUE(fixture.player->EndOfStream(fixture.ticket_, kVideo).ok());
  EXPECT_EQ(fixture.Write(kVideo, 1, 1).code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(fixture.player->EndOfStream(fixture.ticket_, kVideo).code(),
            absl::StatusCode::kFailedPrecondition);
}

TEST(SampleBufferPlayerFlowTest, AStaleWriteIsDroppedWithoutConsumingTheGrant) {
  Fixture fixture;
  ASSERT_TRUE(fixture.player->SetPlaybackRate(1.0).ok());
  fixture.Run();
  fixture.Seek(MediaTime::Zero());
  fixture.Run();
  ASSERT_GT(fixture.GrantMax(kVideo), 0U);
  EXPECT_TRUE(fixture.Write(kVideo, 0, 1, 1).ok());
  EXPECT_TRUE(fixture.session->video.enqueued.empty());
  EXPECT_TRUE(fixture.Write(kVideo, 0, 1).ok());
  EXPECT_EQ(fixture.session->video.enqueued.size(), 1U);
}

TEST(SampleBufferPlayerFlowTest, ANewGrantIsNotLiveUntilTheWriteHasReturned) {
  Fixture fixture;
  ASSERT_TRUE(fixture.player->SetPlaybackRate(1.0).ok());
  fixture.Run();
  const size_t grants = fixture.recorder->Grants(kVideo).size();
  const absl::Status first = fixture.player->WriteSamples(
      fixture.ticket_, kVideo,
      std::span<const EncodedSample>(fixture.video.samples).first(1));
  ASSERT_TRUE(first.ok());
  EXPECT_EQ(
      fixture.player
          ->WriteSamples(fixture.ticket_, kVideo,
                         std::span<const EncodedSample>(fixture.video.samples)
                             .subspan(1, 1))
          .code(),
      absl::StatusCode::kFailedPrecondition);
  fixture.Run();
  EXPECT_EQ(fixture.recorder->Grants(kVideo).size(), grants + 1);
  EXPECT_TRUE(fixture.Write(kVideo, 1, 1).ok());
}

TEST(SampleBufferPlayerFlowTest, ASeekGrantsAfterTheSeekHasReturned) {
  Fixture fixture;
  ASSERT_TRUE(fixture.player->SetPlaybackRate(1.0).ok());
  fixture.Run();
  ASSERT_TRUE(fixture.player->Seek(++fixture.ticket_, MediaTime::Zero()).ok());
  EXPECT_EQ(
      fixture.player
          ->WriteSamples(
              fixture.ticket_, kVideo,
              std::span<const EncodedSample>(fixture.video.samples).first(1))
          .code(),
      absl::StatusCode::kFailedPrecondition);
  fixture.Run();
  EXPECT_TRUE(fixture.Write(kVideo, 0, 1).ok());
}

TEST(SampleBufferPlayerFlowTest,
     ACodecChangeIsRefusedWithoutConsumingTheGrant) {
  Fixture fixture;
  ASSERT_TRUE(fixture.player->SetPlaybackRate(1.0).ok());
  fixture.Run();
  EncodedSample changed = fixture.video.samples[0];
  StreamInfo target = fixture.video.info;
  target.codec = CodecId::kAv1;
  target.codec_string = "av01.0.04M.08";
  changed.config_change = std::make_shared<StreamInfo>(target);
  EXPECT_EQ(fixture.player
                ->WriteSamples(fixture.ticket_, kVideo,
                               std::span<const EncodedSample>(&changed, 1))
                .code(),
            absl::StatusCode::kUnimplemented);
  EXPECT_TRUE(fixture.Write(kVideo, 0, 1).ok());
}

TEST(SampleBufferPlayerFlowTest, ReadyThenPresentingOnceThePrerollIsIn) {
  Fixture fixture;
  ASSERT_TRUE(fixture.player->SetPlaybackRate(1.0).ok());
  fixture.Run();
  EXPECT_TRUE(fixture.recorder->States().empty());
  ASSERT_TRUE(fixture.Write(kVideo, 0, 3).ok());
  EXPECT_EQ(fixture.recorder->States(),
            (std::vector<PlayerState>{PlayerState::kReady,
                                      PlayerState::kPresenting}));
  EXPECT_TRUE(fixture.session->running);
  EXPECT_EQ(fixture.session->rate, 1.0);
  EXPECT_FALSE(fixture.recorder->outside_scope);
  for (const PlayerEvent& event : fixture.recorder->events) {
    EXPECT_EQ(event.ticket, fixture.ticket_);
  }
}

TEST(SampleBufferPlayerFlowTest, ARateOfZeroHoldsTheClockAndReportsReady) {
  Fixture fixture;
  ASSERT_TRUE(fixture.player->SetPlaybackRate(1.0).ok());
  fixture.Run();
  ASSERT_TRUE(fixture.Write(kVideo, 0, 3).ok());
  fixture.session->now = MediaTime::FromMilliseconds(40);
  ASSERT_TRUE(fixture.player->SetPlaybackRate(0.0).ok());
  fixture.Run();
  EXPECT_FALSE(fixture.session->running);
  EXPECT_EQ(fixture.session->holds.back(), MediaTime::FromMilliseconds(40));
  EXPECT_EQ(fixture.recorder->States().back(), PlayerState::kReady);
  ASSERT_TRUE(fixture.player->SetPlaybackRate(2.0).ok());
  fixture.Run();
  EXPECT_TRUE(fixture.session->running);
  EXPECT_EQ(fixture.session->rate, 2.0);
  EXPECT_EQ(fixture.recorder->States().back(), PlayerState::kPresenting);
}

TEST(SampleBufferPlayerFlowTest, ARateChangeWhilePresentingReachesTheClock) {
  Fixture fixture;
  ASSERT_TRUE(fixture.player->SetPlaybackRate(1.0).ok());
  fixture.Run();
  ASSERT_TRUE(fixture.Write(kVideo, 0, 3).ok());
  ASSERT_TRUE(fixture.player->SetPlaybackRate(1.5).ok());
  fixture.Run();
  EXPECT_EQ(fixture.session->rate, 1.5);
  ASSERT_TRUE(fixture.player->SetPreservesPitch(false).ok());
  EXPECT_FALSE(fixture.session->preserves_pitch);
  EXPECT_EQ(fixture.session->starts, 1);
}

TEST(SampleBufferPlayerFlowTest, TheConfiguredEnqueueAheadReplacesTheOption) {
  SampleBufferPlayerOptions options;
  options.enqueue_ahead = TimeDelta::FromSeconds(5);
  Fixture fixture(false, false, options, true, nullptr, {},
                  TimeDelta::FromMilliseconds(100));
  ASSERT_TRUE(fixture.player->SetPlaybackRate(1.0).ok());
  fixture.Run();
  size_t next = 0;
  while (next < fixture.video.samples.size()) {
    const size_t seen = fixture.recorder->Grants(kVideo).size();
    const size_t grant = fixture.GrantMax(kVideo);
    ASSERT_GT(grant, 0U);
    ASSERT_TRUE(fixture.Write(kVideo, next, grant).ok());
    next += grant;
    if (fixture.recorder->Grants(kVideo).size() == seen) {
      break;
    }
  }
  EXPECT_LT(next, fixture.video.samples.size() / 2);
}

TEST(SampleBufferPlayerFlowTest, GrantsStopAtTheEnqueueAheadLimit) {
  SampleBufferPlayerOptions options;
  options.enqueue_ahead = TimeDelta::FromMilliseconds(100);
  Fixture fixture(false, false, options);
  ASSERT_TRUE(fixture.player->SetPlaybackRate(1.0).ok());
  fixture.Run();
  size_t next = 0;
  for (int i = 0; i < 100 && next < fixture.video.samples.size(); ++i) {
    const size_t before = fixture.recorder->Grants(kVideo).size();
    const size_t grant = fixture.GrantMax(kVideo);
    ASSERT_GT(grant, 0U);
    ASSERT_TRUE(fixture.Write(kVideo, next, grant).ok());
    next += grant;
    if (fixture.recorder->Grants(kVideo).size() == before) {
      break;
    }
  }
  ASSERT_LT(next, fixture.video.samples.size());
  MediaTime end = MediaTime::Zero();
  for (size_t i = 0; i < next; ++i) {
    end = std::max(end, EndOf(fixture.video.samples[i]));
  }
  EXPECT_GE(end, fixture.session->now + options.enqueue_ahead);
  const size_t before = fixture.recorder->Grants(kVideo).size();
  fixture.session->now = fixture.session->now + TimeDelta::FromSeconds(1);
  fixture.runner->FireDelayed();
  EXPECT_GT(fixture.recorder->Grants(kVideo).size(), before);
}

TEST(SampleBufferPlayerFlowTest, ABusyRendererHoldsSamplesUntilItIsReady) {
  Fixture fixture;
  fixture.session->video.capacity = 2;
  ASSERT_TRUE(fixture.player->SetPlaybackRate(1.0).ok());
  fixture.Run();
  ASSERT_TRUE(fixture.Write(kVideo, 0, 5).ok());
  EXPECT_EQ(fixture.session->video.enqueued.size(), 2U);
  ASSERT_TRUE(static_cast<bool>(fixture.session->video_wake));
  const size_t grants = fixture.recorder->Grants(kVideo).size();
  fixture.session->video.capacity = -1;
  FakeSession::Fire(fixture.session->video_wake);
  fixture.Run();
  EXPECT_EQ(fixture.session->video.enqueued.size(), 5U);
  EXPECT_GE(fixture.recorder->Grants(kVideo).size(), grants);
  EXPECT_FALSE(static_cast<bool>(fixture.session->video_wake));
}

TEST(SampleBufferPlayerFlowTest, ABusyRendererWithdrawsGrants) {
  Fixture fixture;
  fixture.session->video.capacity = 0;
  ASSERT_TRUE(fixture.player->SetPlaybackRate(1.0).ok());
  fixture.Run();
  const size_t grant = fixture.GrantMax(kVideo);
  ASSERT_TRUE(fixture.Write(kVideo, 0, grant).ok());
  EXPECT_TRUE(fixture.session->video.enqueued.empty());
  EXPECT_EQ(fixture.recorder->Grants(kVideo).size(), 1U);
}

TEST(SampleBufferPlayerFlowTest, ReportsStarvationOfTheClockMaster) {
  Fixture fixture;
  ASSERT_TRUE(fixture.player->SetPlaybackRate(1.0).ok());
  fixture.Run();
  ASSERT_TRUE(fixture.Write(kVideo, 0, 3).ok());
  fixture.session->now = fixture.session->now + TimeDelta::FromSeconds(30);
  fixture.runner->FireDelayed();
  EXPECT_EQ(fixture.recorder->States().back(), PlayerState::kStarved);
  EXPECT_FALSE(fixture.session->running);
}

TEST(SampleBufferPlayerFlowTest, ReportsTheEndOfTheStreamOnceItHasPlayed) {
  Fixture fixture;
  ASSERT_TRUE(fixture.player->SetPlaybackRate(1.0).ok());
  fixture.Run();
  ASSERT_TRUE(fixture.Write(kVideo, 0, 3).ok());
  ASSERT_GT(fixture.GrantMax(kVideo), 0U);
  ASSERT_TRUE(fixture.player->EndOfStream(fixture.ticket_, kVideo).ok());
  fixture.Run();
  EXPECT_EQ(fixture.recorder->States(kVideo), std::vector<PlayerState>{});
  ASSERT_TRUE(static_cast<bool>(fixture.session->end_wake));
  MediaTime expected = MediaTime::Zero();
  for (size_t i = 0; i < 3; ++i) {
    expected = std::max(expected, EndOf(fixture.video.samples[i]));
  }
  EXPECT_EQ(fixture.session->end_time, expected);
  fixture.session->now = fixture.session->end_time;
  FakeSession::Fire(fixture.session->end_wake);
  fixture.Run();
  EXPECT_EQ(fixture.recorder->States(kVideo),
            std::vector<PlayerState>{PlayerState::kEndOfStream});
  EXPECT_EQ(fixture.recorder->States().back(), PlayerState::kEndOfStream);
  EXPECT_FALSE(fixture.session->running);
  EXPECT_EQ(fixture.player->EndOfStream(fixture.ticket_, kVideo).code(),
            absl::StatusCode::kFailedPrecondition);
}

TEST(SampleBufferPlayerSeekTest, ASeekResetsTheGenerationAndHoldsTheClock) {
  Fixture fixture;
  ASSERT_TRUE(fixture.player->SetPlaybackRate(1.0).ok());
  fixture.Run();
  ASSERT_TRUE(fixture.Write(kVideo, 0, 3).ok());
  const int flushes = fixture.session->video.flushes;
  const size_t events = fixture.recorder->events.size();
  fixture.Seek(MediaTime::FromSeconds(1));
  EXPECT_GT(fixture.session->video.flushes, flushes);
  EXPECT_TRUE(fixture.session->video.enqueued.empty());
  EXPECT_EQ(fixture.session->holds.back(), MediaTime::FromSeconds(1));
  EXPECT_FALSE(fixture.session->running);
  EXPECT_GT(fixture.session->cancels, 0);
  const std::vector<NeedsData> grants = fixture.recorder->Grants(kVideo);
  ASSERT_GT(grants.size(), 1U);
  EXPECT_EQ(fixture.recorder->events.size(), events + 1);
  const auto snapshot = fixture.player->GetSnapshot();
  ASSERT_TRUE(snapshot.ok());
  EXPECT_EQ(snapshot->media_time, MediaTime::FromSeconds(1));
  EXPECT_EQ(snapshot->frames.decoded, 0U);
}

TEST(SampleBufferPlayerSeekTest, TicketsMustIncreaseAndPositionsBeFinite) {
  Fixture fixture;
  EXPECT_EQ(fixture.player->Seek(1, MediaTime::Zero()).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(fixture.player->Seek(2, MediaTime::Unknown()).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(fixture.player->Seek(2, MediaTime::Infinite()).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_TRUE(fixture.player->Seek(2, MediaTime::Zero()).ok());
  EXPECT_EQ(fixture.player->Flush(2).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_TRUE(fixture.player->Flush(3).ok());
}

TEST(SampleBufferPlayerSeekTest, AFlushKeepsThePosition) {
  Fixture fixture;
  ASSERT_TRUE(fixture.player->SetPlaybackRate(1.0).ok());
  fixture.Run();
  ASSERT_TRUE(fixture.Write(kVideo, 0, 3).ok());
  fixture.session->now = MediaTime::FromMilliseconds(120);
  ASSERT_TRUE(fixture.player->Flush(2).ok());
  fixture.ticket_ = 2;
  fixture.Run();
  EXPECT_EQ(fixture.session->holds.back(), MediaTime::FromMilliseconds(120));
  EXPECT_TRUE(fixture.session->video.enqueued.empty());
}

TEST(SampleBufferPlayerSeekTest, EventsOfAnOlderGenerationAreNotDelivered) {
  Fixture fixture;
  ASSERT_TRUE(fixture.player->SetPlaybackRate(1.0).ok());
  ASSERT_TRUE(fixture.player->Seek(2, MediaTime::Zero()).ok());
  fixture.ticket_ = 2;
  fixture.Run();
  for (const PlayerEvent& event : fixture.recorder->events) {
    EXPECT_EQ(event.ticket, 2U);
  }
}

TEST(SampleBufferPlayerSeekTest,
     SamplesBeforeTheTargetAreNotShownOrCountedAsDrops) {
  Fixture fixture;
  const MediaTime target = StartOf(fixture.video.samples[10]);
  fixture.Seek(target);
  ASSERT_TRUE(fixture.player->SetPlaybackRate(1.0).ok());
  fixture.Run();
  const size_t grant = fixture.GrantMax(kVideo);
  ASSERT_GT(grant, 0U);
  ASSERT_TRUE(fixture.Write(kVideo, 0, grant).ok());
  const auto snapshot = fixture.player->GetSnapshot();
  ASSERT_TRUE(snapshot.ok());
  EXPECT_EQ(snapshot->frames.decoded,
            std::min(grant, fixture.video.samples.size()));
  EXPECT_EQ(snapshot->frames.dropped, 0U);
}

uint32_t SeekSeed() { return 7; }

bool IsHidden(CMSampleBufferRef buffer) {
  CFArrayRef attachments = CMSampleBufferGetSampleAttachmentsArray(buffer, 0U);
  if (attachments == nullptr || CFArrayGetCount(attachments) == 0) {
    return false;
  }
  const auto* first =
      static_cast<CFDictionaryRef>(CFArrayGetValueAtIndex(attachments, 0));
  return CFDictionaryGetValue(first, kCMSampleAttachmentKey_DoNotDisplay) ==
         kCFBooleanTrue;
}

size_t KeyFrameFor(const Clip& clip, MediaTime target) {
  size_t key = 0;
  for (size_t i = 0; i < clip.samples.size(); ++i) {
    if (clip.samples[i].key_frame && StartOf(clip.samples[i]) <= target) {
      key = i;
    }
  }
  return key;
}

TEST(SampleBufferPlayerSeekTest, HundredRandomSeeksKeepThePlayerAlive) {
  Fixture fixture;
  ASSERT_TRUE(fixture.player->SetPlaybackRate(1.0).ok());
  fixture.Run();
  std::mt19937 random(SeekSeed());
  for (int i = 0; i < 100; ++i) {
    const size_t target = random() % fixture.video.samples.size();
    fixture.Seek(StartOf(fixture.video.samples[target]));
    const size_t grant = fixture.GrantMax(kVideo);
    ASSERT_GT(grant, 0U);
    ASSERT_TRUE(fixture.Write(kVideo, 0, std::min<size_t>(grant, 4)).ok()) << i;
    EXPECT_LE(fixture.session->video.enqueued.size(), 4U);
  }
  EXPECT_TRUE(fixture.recorder->Errors().empty());
}

TEST(SampleBufferPlayerSeekTest, AFrameEndingOnTheRoundedTargetIsNotShown) {
  Fixture fixture;
  const MediaTime target = StartOf(fixture.video.samples[2]);
  fixture.Seek(target);
  ASSERT_TRUE(fixture.player->SetPlaybackRate(1.0).ok());
  fixture.Run();
  size_t next = 0;
  while (next < 3) {
    const size_t grant = std::min(fixture.GrantMax(kVideo), 3 - next);
    ASSERT_GT(grant, 0U);
    ASSERT_TRUE(fixture.Write(kVideo, next, grant).ok());
    next += grant;
  }
  const auto& enqueued = fixture.session->video.enqueued;
  ASSERT_EQ(enqueued.size(), 3U);
  EXPECT_TRUE(IsHidden(enqueued[0].get()));
  EXPECT_FALSE(IsHidden(enqueued[1].get()));
  EXPECT_FALSE(IsHidden(enqueued[2].get()));
}

TEST(SampleBufferPlayerErrorTest,
     ADecodeFailureIsReportedOnceAndStopsTheClock) {
  Fixture fixture;
  ASSERT_TRUE(fixture.player->SetPlaybackRate(1.0).ok());
  fixture.Run();
  ASSERT_TRUE(fixture.Write(kVideo, 0, 3).ok());
  fixture.session->video.status = absl::DataLossError("decode failed");
  fixture.runner->FireDelayed();
  fixture.runner->FireDelayed();
  const std::vector<PortError> errors = fixture.recorder->Errors();
  ASSERT_EQ(errors.size(), 1U);
  EXPECT_EQ(errors[0].category, PortErrorCategory::kDecode);
  EXPECT_EQ(errors[0].recovery, RecoveryHint::kRecreate);
  EXPECT_EQ(errors[0].status.code(), absl::StatusCode::kDataLoss);
  EXPECT_FALSE(fixture.session->running);
}

TEST(SampleBufferPlayerErrorTest,
     AnInterruptedSessionIsATransientPlatformError) {
  Fixture fixture;
  ASSERT_TRUE(fixture.player->SetPlaybackRate(1.0).ok());
  fixture.Run();
  ASSERT_TRUE(fixture.Write(kVideo, 0, 3).ok());
  fixture.session->video.status = absl::UnavailableError("interrupted");
  fixture.runner->FireDelayed();
  const std::vector<PortError> errors = fixture.recorder->Errors();
  ASSERT_EQ(errors.size(), 1U);
  EXPECT_EQ(errors[0].category, PortErrorCategory::kPlatform);
  EXPECT_EQ(errors[0].recovery, RecoveryHint::kTransient);
}

TEST(SampleBufferPlayerErrorTest, ASeekClearsAFailureAndTheNextOneIsReported) {
  Fixture fixture;
  ASSERT_TRUE(fixture.player->SetPlaybackRate(1.0).ok());
  fixture.Run();
  ASSERT_TRUE(fixture.Write(kVideo, 0, 3).ok());
  fixture.session->video.status = absl::InternalError("broken");
  fixture.runner->FireDelayed();
  ASSERT_EQ(fixture.recorder->Errors().size(), 1U);
  EXPECT_EQ(fixture.recorder->Errors()[0].recovery, RecoveryHint::kFatal);
  fixture.session->video.status = absl::OkStatus();
  fixture.Seek(MediaTime::Zero());
  ASSERT_TRUE(fixture.Write(kVideo, 0, 3).ok());
  EXPECT_EQ(fixture.recorder->Errors().size(), 1U);
  fixture.session->video.status = absl::InternalError("broken again");
  fixture.runner->FireDelayed();
  EXPECT_EQ(fixture.recorder->Errors().size(), 2U);
}

TEST(SampleBufferPlayerErrorTest,
     ABackgroundedRendererIsFedAgainWithoutAnError) {
  SampleBufferPlayerOptions options;
  options.enqueue_ahead = TimeDelta::FromSeconds(5);
  Fixture fixture(false, false, options);
  ASSERT_TRUE(fixture.player->SetPlaybackRate(1.0).ok());
  fixture.Run();
  ASSERT_TRUE(fixture.Write(kVideo, 0, 5).ok());
  ASSERT_EQ(fixture.session->video.enqueued.size(), 5U);
  fixture.session->video.requires_flush = true;
  fixture.session->now = MediaTime::FromMilliseconds(1);
  const size_t next = 5;
  const size_t grant = fixture.GrantMax(kVideo);
  ASSERT_GT(grant, 0U);
  ASSERT_TRUE(fixture.Write(kVideo, next, 1).ok());
  EXPECT_TRUE(fixture.recorder->Errors().empty());
  EXPECT_FALSE(fixture.session->video.requires_flush);
  EXPECT_EQ(fixture.session->video.enqueued.size(), 6U);
}

SampleBufferPlayerOptions LongEnqueueAhead() {
  SampleBufferPlayerOptions options;
  options.enqueue_ahead = TimeDelta::FromSeconds(5);
  return options;
}

TEST(SampleBufferPlayerBackgroundTest,
     APausedPlayerIsFedAgainWhenTheApplicationReturns) {
  Fixture fixture(false, true, LongEnqueueAhead());
  ASSERT_TRUE(fixture.Write(kVideo, 0, 5).ok());
  ASSERT_EQ(fixture.session->video.enqueued.size(), 5U);
  fixture.session->video.requires_flush = true;
  fixture.session->video.can_resume = false;
  fixture.session->video.status = absl::InternalError("interrupted");
  FakeSession::Fire(fixture.session->video_wake);
  fixture.Run();
  EXPECT_EQ(fixture.session->video.flushes, 0);

  fixture.session->video.can_resume = true;
  ASSERT_TRUE(fixture.session->resumption_wake);
  fixture.session->resumption_wake();
  fixture.Run();
  EXPECT_EQ(fixture.session->video.flushes, 1);
  EXPECT_EQ(fixture.session->video.enqueued.size(), 5U);
  EXPECT_TRUE(fixture.recorder->Errors().empty());
}

TEST(SampleBufferPlayerBackgroundTest,
     KeepsAudioAndTheClockRunningWhileVideoCannotDecode) {
  Fixture fixture(true, false, LongEnqueueAhead());
  ASSERT_TRUE(fixture.player->SetPlaybackRate(1.0).ok());
  fixture.Run();
  ASSERT_TRUE(fixture.Write(kVideo, 0, 10).ok());
  ASSERT_TRUE(fixture.Write(kAudio, 0, 40).ok());
  ASSERT_TRUE(fixture.session->running);
  const size_t shown = fixture.session->video.enqueued.size();
  fixture.session->video.requires_flush = true;
  fixture.session->video.can_resume = false;
  fixture.session->video.status = absl::InternalError("interrupted");
  fixture.session->now = MediaTime::FromMilliseconds(40);
  ASSERT_TRUE(fixture.Write(kVideo, 10, 5).ok());
  EXPECT_TRUE(fixture.session->running);
  EXPECT_EQ(fixture.session->video.enqueued.size(), shown);
  EXPECT_EQ(fixture.session->video.flushes, 0);
  EXPECT_TRUE(fixture.recorder->Errors().empty());

  fixture.session->video.can_resume = true;
  fixture.session->resumption_wake();
  fixture.Run();
  EXPECT_EQ(fixture.session->video.flushes, 1);
  EXPECT_EQ(fixture.session->video.enqueued.size(), 15U);
  EXPECT_TRUE(fixture.recorder->Errors().empty());
}

TEST(SampleBufferPlayerBackgroundTest,
     ARefeedContinuesWhenTheRendererIsReadyAgain) {
  Fixture fixture(false, true, LongEnqueueAhead());
  ASSERT_TRUE(fixture.Write(kVideo, 0, 5).ok());
  fixture.session->video.requires_flush = true;
  fixture.session->video.capacity = 2;
  fixture.session->resumption_wake();
  fixture.Run();
  EXPECT_EQ(fixture.session->video.enqueued.size(), 2U);
  ASSERT_TRUE(fixture.session->video_wake);
  fixture.session->video.capacity = -1;
  FakeSession::Fire(fixture.session->video_wake);
  fixture.Run();
  EXPECT_EQ(fixture.session->video.enqueued.size(), 5U);
  EXPECT_TRUE(fixture.recorder->Errors().empty());
}

TEST(SampleBufferPlayerBackgroundTest, AStoppedPlayerStopsWatching) {
  Fixture fixture;
  ASSERT_TRUE(fixture.session->resumption_wake);
  ASSERT_TRUE(fixture.player->Stop().ok());
  EXPECT_FALSE(fixture.session->resumption_wake);
}

uint32_t StressSeed() { return 20261223; }

void SeekAndExpectNothingStale(Fixture& fixture, MediaTime position) {
  const int flushes = fixture.session->video.flushes;
  const size_t grants = fixture.recorder->Grants(kVideo).size();
  const SeekTicket stale = fixture.ticket_;
  fixture.Seek(position);
  ASSERT_EQ(fixture.session->video.flushes, flushes + 1);
  ASSERT_GT(fixture.recorder->Grants(kVideo).size(), grants);
  ASSERT_TRUE(fixture.Write(kVideo, 0, 1, stale).ok());
  ASSERT_TRUE(fixture.session->video.enqueued.empty());
  ASSERT_EQ(fixture.session->now, position);
}

void ExpectHiddenBefore(const Fixture& fixture, size_t first,
                        MediaTime position) {
  const std::vector<SampleBuffer>& enqueued = fixture.session->video.enqueued;
  for (size_t i = 0; i < enqueued.size(); ++i) {
    EXPECT_EQ(IsHidden(enqueued[i].get()),
              StartOf(fixture.video.samples[first + i]) < position)
        << "sample " << first + i;
  }
}

void SeekAndRefill(Fixture& fixture, size_t target, size_t count) {
  const std::vector<EncodedSample>& samples = fixture.video.samples;
  const MediaTime position =
      ToMediaTime(samples[target].pts, Rounding::kNearest)
          .value_or(MediaTime::Unknown());
  while (target > 0 && !samples[target].key_frame) {
    --target;
  }
  ASSERT_NO_FATAL_FAILURE(SeekAndExpectNothingStale(fixture, position));
  ASSERT_TRUE(fixture.Write(kVideo, target, count).ok());
  ASSERT_EQ(fixture.session->video.enqueued.size(),
            std::min(count, samples.size() - target));
  ExpectHiddenBefore(fixture, target, position);
}

TEST(SampleBufferPlayerStressTest,
     AHundredRandomSeeksNeverStallOrShowAStaleFrame) {
  Fixture fixture(false, true, LongEnqueueAhead());
  std::mt19937 random(StressSeed());
  std::uniform_int_distribution<size_t> pick(0,
                                             fixture.video.samples.size() - 1);
  for (int seek = 0; seek < 100; ++seek) {
    SCOPED_TRACE(seek);
    const size_t target = pick(random);
    ASSERT_NO_FATAL_FAILURE(
        SeekAndRefill(fixture, target, 1 + (pick(random) % 8)));
  }
  EXPECT_TRUE(fixture.recorder->Errors().empty());
}

TEST(SampleBufferPlayerControlTest, ValidatesItsArguments) {
  Fixture fixture;
  EXPECT_EQ(fixture.player->SetPlaybackRate(-1.0).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(fixture.player->SetPlaybackRate(std::nan("")).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(fixture.player->SetVolume(1.5).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_TRUE(fixture.player->SetVolume(0.5).ok());
  EXPECT_EQ(fixture.player->SetBounds(kAudio, Bounds(0, 0, 0, 0, 0)).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(fixture.player->SetBounds(kVideo, Bounds(0, 0, -1, 0, 0)).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_TRUE(fixture.player->SetBounds(kVideo, Bounds(1, 2, 3, 4, 5)).ok());
  EXPECT_TRUE(fixture.player->SetBounds(kVideo, Bounds(0, 0, 0, 0, 0)).ok());
  EXPECT_EQ(fixture.player->GetCurrentFrame(kVideo).status().code(),
            absl::StatusCode::kInvalidArgument);
  const MediaFragment fragment;
  EXPECT_EQ(fixture.player->WriteFragment(1, kVideo, fragment).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(fixture.player->TruncateTrack(1, kVideo, MediaTime::Zero()).code(),
            absl::StatusCode::kUnimplemented);
}

TEST(SampleBufferPlayerControlTest, StopIsTerminalAndIdempotent) {
  Fixture fixture;
  ASSERT_TRUE(fixture.player->SetPlaybackRate(1.0).ok());
  fixture.Run();
  ASSERT_TRUE(fixture.Write(kVideo, 0, 3).ok());
  const size_t events = fixture.recorder->events.size();
  ASSERT_TRUE(fixture.player->Stop().ok());
  EXPECT_TRUE(fixture.player->Stop().ok());
  EXPECT_FALSE(fixture.session->running);
  EXPECT_EQ(fixture.player->SetPlaybackRate(1.0).code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(fixture.player->Seek(9, MediaTime::Zero()).code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(fixture.player->GetSnapshot().status().code(),
            absl::StatusCode::kFailedPrecondition);
  fixture.runner->FireDelayed();
  fixture.Run();
  EXPECT_EQ(fixture.recorder->events.size(), events);
}

TEST(SampleBufferPlayerControlTest, TasksOutliveThePlayer) {
  auto fixture = std::make_unique<Fixture>();
  ASSERT_TRUE(fixture->player->SetPlaybackRate(1.0).ok());
  ASSERT_TRUE(fixture->Write(kVideo, 0, 3).ok());
  const auto runner = fixture->runner;
  fixture->player.reset();
  runner->FireDelayed();
  runner->RunPending();
  SUCCEED();
}

TEST(SampleBufferPlayerAudioTest, AudioIsTheClockMasterAndStarvesPlayback) {
  Fixture fixture(true);
  ASSERT_TRUE(fixture.player->SetPlaybackRate(1.0).ok());
  fixture.Run();
  ASSERT_GT(fixture.GrantMax(kVideo), 0U);
  ASSERT_GT(fixture.GrantMax(kAudio), 0U);
  ASSERT_TRUE(fixture.Write(kVideo, 0, 3).ok());
  EXPECT_TRUE(fixture.recorder->States().empty());
  ASSERT_TRUE(fixture.Write(kAudio, 0, 12).ok());
  EXPECT_EQ(fixture.recorder->States(),
            (std::vector<PlayerState>{PlayerState::kReady,
                                      PlayerState::kPresenting}));
  EXPECT_FALSE(fixture.session->audio.enqueued.empty());
  fixture.session->now = fixture.session->now + TimeDelta::FromSeconds(10);
  fixture.runner->FireDelayed();
  EXPECT_EQ(fixture.recorder->States().back(), PlayerState::kStarved);
}

TEST(SampleBufferPlayerAudioTest, VolumeAndAudibleRangeReachTheRenderer) {
  Fixture fixture(true);
  ASSERT_TRUE(fixture.player->SetVolume(0.25).ok());
  EXPECT_EQ(fixture.session->audio.volume, 0.25);
  ASSERT_TRUE(fixture.player->SetPlaybackRate(8.0).ok());
  EXPECT_TRUE(fixture.session->audio.muted);
  ASSERT_TRUE(fixture.player->SetPlaybackRate(1.0).ok());
  EXPECT_FALSE(fixture.session->audio.muted);
}

TEST(SampleBufferPlayerAudioTest, AudioBeforeTheSeekTargetIsNotEnqueued) {
  Fixture fixture(true);
  fixture.Seek(MediaTime::FromMilliseconds(500));
  ASSERT_TRUE(fixture.player->SetPlaybackRate(1.0).ok());
  fixture.Run();
  const size_t grant = fixture.GrantMax(kAudio);
  ASSERT_GT(grant, 0U);
  ASSERT_TRUE(fixture.Write(kAudio, 0, std::min<size_t>(grant, 10)).ok());
  EXPECT_TRUE(fixture.session->audio.enqueued.empty());
}

TEST(SampleBufferPlayerAudioTest, SeekUsesTheEncodedAudioDuration) {
  Fixture fixture(true);
  ASSERT_FALSE(fixture.audio.samples.empty());
  auto& sample = fixture.audio.samples.front();
  sample.pts = {.value = 0, .time_base = Rational::Of(1, 1000)};
  sample.duration = {.value = 1, .time_base = Rational::Of(1, 1000)};
  fixture.Seek(MediaTime::FromMilliseconds(2));
  ASSERT_TRUE(fixture.player->SetPlaybackRate(1.0).ok());
  fixture.Run();
  ASSERT_GT(fixture.GrantMax(kAudio), 0U);
  ASSERT_TRUE(fixture.Write(kAudio, 0, 1).ok());
  EXPECT_TRUE(fixture.session->audio.enqueued.empty());
}

TEST(SampleBufferPlayerAudioTest, ABusyAudioRendererHoldsItsSamples) {
  Fixture fixture(true);
  fixture.session->audio.capacity = 1;
  ASSERT_TRUE(fixture.player->SetPlaybackRate(1.0).ok());
  fixture.Run();
  size_t audible = 0;
  for (size_t i = 0; i < 4; ++i) {
    audible += EndOf(fixture.audio.samples[i]) > MediaTime::Zero() ? 1 : 0;
  }
  ASSERT_GT(audible, 1U);
  ASSERT_TRUE(fixture.Write(kAudio, 0, 4).ok());
  EXPECT_EQ(fixture.session->audio.enqueued.size(), 1U);
  ASSERT_TRUE(static_cast<bool>(fixture.session->audio_wake));
  fixture.session->audio.capacity = -1;
  FakeSession::Fire(fixture.session->audio_wake);
  fixture.Run();
  EXPECT_EQ(fixture.session->audio.enqueued.size(), audible);
}

TEST(SampleBufferPlayerAudioTest, AnAudioOnlyPlayerPlaysToTheEnd) {
  Fixture fixture(true, false, {}, false);
  ASSERT_TRUE(fixture.player->SetPlaybackRate(1.0).ok());
  fixture.Run();
  EXPECT_TRUE(fixture.recorder->Grants(kVideo).empty());
  ASSERT_GT(fixture.GrantMax(kAudio), 0U);
  ASSERT_TRUE(fixture.Write(kAudio, 0, 12).ok());
  EXPECT_EQ(fixture.recorder->States(),
            (std::vector<PlayerState>{PlayerState::kReady,
                                      PlayerState::kPresenting}));
  ASSERT_TRUE(fixture.player->EndOfStream(fixture.ticket_, kAudio).ok());
  fixture.Run();
  ASSERT_TRUE(static_cast<bool>(fixture.session->end_wake));
  fixture.session->now = fixture.session->end_time;
  FakeSession::Fire(fixture.session->end_wake);
  fixture.Run();
  EXPECT_EQ(fixture.recorder->States(kAudio),
            std::vector<PlayerState>{PlayerState::kEndOfStream});
  EXPECT_EQ(fixture.recorder->States().back(), PlayerState::kEndOfStream);
  EXPECT_FALSE(fixture.session->running);
  EXPECT_TRUE(fixture.player->SetBounds(kAudio, Bounds(0, 0, 0, 0, 0)).code() ==
              absl::StatusCode::kInvalidArgument);
}

TEST(SampleBufferPlayerAudioTest, AFailedStartIsReportedAsAnOutputError) {
  Fixture fixture;
  fixture.session->start_status = absl::InternalError("cannot start");
  ASSERT_TRUE(fixture.player->SetPlaybackRate(1.0).ok());
  fixture.Run();
  ASSERT_TRUE(fixture.Write(kVideo, 0, 3).ok());
  const std::vector<PortError> errors = fixture.recorder->Errors();
  ASSERT_EQ(errors.size(), 1U);
  EXPECT_EQ(errors[0].category, PortErrorCategory::kOutput);
}

class RealRunner final : public ControlTaskRunner {
 public:
  RealRunner() : thread_([this] { Loop(); }) {}
  RealRunner(const RealRunner&) = delete;
  RealRunner& operator=(const RealRunner&) = delete;
  ~RealRunner() override {
    {
      const std::scoped_lock lock(mutex_);
      done_ = true;
    }
    wake_.notify_all();
    thread_.join();
  }

  absl::Status PostTask(Task task, absl::Duration delay) override {
    {
      const std::scoped_lock lock(mutex_);
      queue_.push(
          {std::chrono::steady_clock::now() +
               std::chrono::microseconds(absl::ToInt64Microseconds(delay)),
           serial_++, std::make_shared<Task>(std::move(task))});
    }
    wake_.notify_all();
    return absl::OkStatus();
  }
  [[nodiscard]] bool RunsTasksInCurrentSequence() const override {
    return std::this_thread::get_id() == thread_.get_id();
  }

  void RunAndWait(std::function<void()> task) {
    std::mutex mutex;
    std::condition_variable done;
    bool finished = false;
    static_cast<void>(PostTask(
        [&] {
          task();
          const std::scoped_lock lock(mutex);
          finished = true;
          done.notify_all();
        },
        absl::ZeroDuration()));
    std::unique_lock lock(mutex);
    done.wait(lock, [&] { return finished; });
  }

 private:
  struct Item {
    std::chrono::steady_clock::time_point due;
    uint64_t serial;
    std::shared_ptr<Task> task;
    bool operator>(const Item& other) const {
      return due != other.due ? due > other.due : serial > other.serial;
    }
  };

  void Loop() {
    std::unique_lock lock(mutex_);
    while (!done_) {
      if (queue_.empty()) {
        wake_.wait(lock);
        continue;
      }
      const auto due = queue_.top().due;
      if (due > std::chrono::steady_clock::now()) {
        wake_.wait_until(lock, due);
        continue;
      }
      const std::shared_ptr<Task> task = queue_.top().task;
      queue_.pop();
      lock.unlock();
      std::move (*task)();
      lock.lock();
    }
  }

  std::mutex mutex_;
  std::condition_variable wake_;
  std::priority_queue<Item, std::vector<Item>, std::greater<>> queue_;
  uint64_t serial_ = 0;
  bool done_ = false;
  std::thread thread_;
};

class LiveReceiver final : public PlayerCallbacks {
 public:
  absl::Status OnEvent(PlayerEvent event) override {
    const std::scoped_lock lock(mutex);
    events.push_back(std::move(event));
    changed.notify_all();
    return absl::OkStatus();
  }

  template <typename Predicate>
  bool WaitFor(Predicate predicate) {
    std::unique_lock lock(mutex);
    return changed.wait_for(lock, std::chrono::seconds(20),
                            [&] { return predicate(events); });
  }

  std::mutex mutex;
  std::condition_variable changed;
  std::vector<PlayerEvent> events;
};

class LiveFeeder {
 public:
  LiveFeeder(RealRunner& runner, Player& player, const Clip& clip,
             std::shared_ptr<LiveReceiver> receiver)
      : runner_(&runner),
        player_(&player),
        clip_(&clip),
        receiver_(std::move(receiver)) {}

  void SeekTo(SeekTicket ticket, size_t from) {
    ticket_ = ticket;
    next_ = from;
  }

  void Pump() {
    for (const NeedsData& needs : NewGrants()) {
      runner_->RunAndWait([&] { Answer(needs); });
    }
  }

 private:
  std::vector<NeedsData> NewGrants() {
    std::vector<NeedsData> grants;
    const std::scoped_lock lock(receiver_->mutex);
    for (size_t i = seen_; i < receiver_->events.size(); ++i) {
      const PlayerEvent& event = receiver_->events[i];
      if (const auto* needs = std::get_if<NeedsData>(&event.detail);
          needs != nullptr && event.ticket == ticket_) {
        grants.push_back(*needs);
      }
    }
    seen_ = receiver_->events.size();
    return grants;
  }

  void Answer(const NeedsData& needs) {
    if (next_ >= clip_->samples.size()) {
      EXPECT_TRUE(player_->EndOfStream(ticket_, needs.track_id).ok());
      return;
    }
    const size_t count =
        std::min(needs.max_samples, clip_->samples.size() - next_);
    EXPECT_TRUE(
        player_
            ->WriteSamples(ticket_, needs.track_id,
                           std::span<const EncodedSample>(clip_->samples)
                               .subspan(next_, count))
            .ok());
    next_ += count;
  }

  RealRunner* runner_;
  Player* player_;
  const Clip* clip_;
  std::shared_ptr<LiveReceiver> receiver_;
  size_t seen_ = 0;
  size_t next_ = 0;
  SeekTicket ticket_ = 1;
};

bool Reached(const std::vector<PlayerEvent>& events, SeekTicket ticket,
             PlayerState wanted) {
  return std::ranges::any_of(events, [&](const PlayerEvent& event) {
    const auto* state = std::get_if<StateChanged>(&event.detail);
    return event.ticket == ticket && state != nullptr &&
           state->state == wanted && !state->track_id.has_value();
  });
}

bool WaitFor(LiveFeeder& feeder, LiveReceiver& receiver, SeekTicket ticket,
             PlayerState wanted) {
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(20);
  while (std::chrono::steady_clock::now() < deadline) {
    feeder.Pump();
    {
      const std::scoped_lock lock(receiver.mutex);
      if (Reached(receiver.events, ticket, wanted)) {
        return true;
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return false;
}

void ExpectNoPortError(LiveReceiver& receiver) {
  const std::scoped_lock lock(receiver.mutex);
  for (const PlayerEvent& event : receiver.events) {
    EXPECT_FALSE(std::holds_alternative<PortError>(event.detail));
  }
}

void ExpectPlayedThrough(Player& player, const Clip& clip) {
  const auto snapshot = player.GetSnapshot();
  ASSERT_TRUE(snapshot.ok());
  EXPECT_GE(snapshot->media_time, LastEnd(clip));
  EXPECT_EQ(snapshot->frames.decoded, clip.samples.size());
  EXPECT_TRUE(player.Stop().ok());
}

struct RendererPlayback {
  void Create(const Clip& clip, double rate) {
    auto session = CreateSystemSampleBufferSession(true, false);
    ASSERT_TRUE(session.ok()) << session.status();
    PlayerConfig config;
    config.streams.push_back({.info = clip.info,
                              .encryption_scheme = std::nullopt,
                              .output_mode = OutputMode::kPunchOut});
    runner->RunAndWait([&] {
      auto created = CreateSampleBufferPlayer(config, receiver,
                                              {.session = *std::move(session),
                                               .control = runner,
                                               .options = {},
                                               .audio_session = nullptr});
      ASSERT_TRUE(created.ok()) << created.status();
      player = *std::move(created);
      ASSERT_TRUE(player->SetPlaybackRate(rate).ok());
    });
    ASSERT_NE(player, nullptr);
  }

  std::shared_ptr<RealRunner> runner = std::make_shared<RealRunner>();
  std::shared_ptr<LiveReceiver> receiver = std::make_shared<LiveReceiver>();
  std::unique_ptr<Player> player;
};

bool SeekAndExpectPresentation(RendererPlayback& playback, LiveFeeder& feeder,
                               const Clip& clip, SeekTicket ticket,
                               MediaTime target) {
  feeder.SeekTo(ticket, KeyFrameFor(clip, target));
  playback.runner->RunAndWait(
      [&] { EXPECT_TRUE(playback.player->Seek(ticket, target).ok()); });
  const bool presented =
      WaitFor(feeder, *playback.receiver, ticket, PlayerState::kPresenting);
  playback.runner->RunAndWait([&] {
    const auto snapshot = playback.player->GetSnapshot();
    ASSERT_TRUE(snapshot.ok());
    EXPECT_GE(snapshot->media_time, target);
  });
  EXPECT_TRUE(presented) << "seek " << ticket << " to "
                         << target.InMicroseconds();
  return presented;
}

std::vector<MediaTime> RandomTargetsThenTheStart(const Clip& clip) {
  std::mt19937 random(SeekSeed());
  std::vector<MediaTime> targets(100);
  std::ranges::generate(targets, [&] {
    return StartOf(clip.samples[random() % clip.samples.size()]);
  });
  targets.push_back(MediaTime::Zero());
  return targets;
}

void ExpectStoppedAtTheEnd(Player& player, const Clip& clip) {
  const auto snapshot = player.GetSnapshot();
  ASSERT_TRUE(snapshot.ok());
  EXPECT_GE(snapshot->media_time, LastEnd(clip));
  EXPECT_TRUE(player.Stop().ok());
}

void ExpectPlaysFromTheStartToTheEnd(RendererPlayback& playback,
                                     LiveFeeder& feeder, const Clip& clip,
                                     SeekTicket ticket) {
  playback.runner->RunAndWait(
      [&] { EXPECT_TRUE(playback.player->SetPlaybackRate(4.0).ok()); });
  EXPECT_TRUE(
      WaitFor(feeder, *playback.receiver, ticket, PlayerState::kEndOfStream));
  ExpectNoPortError(*playback.receiver);
  playback.runner->RunAndWait(
      [&] { ExpectStoppedAtTheEnd(*playback.player, clip); });
}

void SeekAtRandomThroughTheRenderers(const Clip& clip) {
  RendererPlayback playback;
  ASSERT_NO_FATAL_FAILURE(playback.Create(clip, 1.0));
  LiveFeeder feeder(*playback.runner, *playback.player, clip,
                    playback.receiver);
  SeekTicket ticket = 1;
  const bool every_seek_presented = std::ranges::all_of(
      RandomTargetsThenTheStart(clip), [&](MediaTime target) {
        return SeekAndExpectPresentation(playback, feeder, clip, ++ticket,
                                         target);
      });
  if (every_seek_presented) {
    ExpectPlaysFromTheStartToTheEnd(playback, feeder, clip, ticket);
  }
}

void PlayToTheEndThroughTheRenderers(const Clip& clip) {
  RendererPlayback playback;
  ASSERT_NO_FATAL_FAILURE(playback.Create(clip, 4.0));
  LiveFeeder feeder(*playback.runner, *playback.player, clip,
                    playback.receiver);
  EXPECT_TRUE(
      WaitFor(feeder, *playback.receiver, 1, PlayerState::kEndOfStream));
  ExpectNoPortError(*playback.receiver);
  playback.runner->RunAndWait(
      [&] { ExpectPlayedThrough(*playback.player, clip); });
}

Clip VideoClip(const std::string& name) {
  Clip clip = LoadClip(name, StreamType::kVideo);
  clip.info.track_id = kVideo;
  for (EncodedSample& sample : clip.samples) {
    sample.track_id = kVideo;
  }
  return clip;
}

int64_t Ticks(MediaTime time, const Rational& time_base) {
  return time.InMicroseconds() * time_base.denominator() /
         (time_base.numerator() * 1'000'000);
}

Clip Joined(const std::string& first, const std::string& second) {
  Clip clip = VideoClip(first);
  Clip next = VideoClip(second);
  const MediaTime offset = LastEnd(clip);
  for (EncodedSample& sample : next.samples) {
    sample.pts.value += Ticks(offset, sample.pts.time_base);
    sample.dts.value += Ticks(offset, sample.dts.time_base);
  }
  next.samples.front().config_change = std::make_shared<StreamInfo>(next.info);
  clip.samples.insert(clip.samples.end(), next.samples.begin(),
                      next.samples.end());
  return clip;
}

class SampleBufferPlayerSystemTest
    : public ::testing::TestWithParam<const char*> {};

TEST_P(SampleBufferPlayerSystemTest, PlaysTheClipToTheEndThroughTheRenderers) {
  PlayToTheEndThroughTheRenderers(VideoClip(GetParam()));
}

TEST_P(SampleBufferPlayerSystemTest, SurvivesAHundredRandomSeeks) {
  SeekAtRandomThroughTheRenderers(VideoClip(GetParam()));
}

class SampleBufferPlayerCodecChangeTest
    : public ::testing::TestWithParam<std::pair<std::string, std::string>> {};

TEST_P(SampleBufferPlayerCodecChangeTest, PlaysAcrossTheChangeInPlace) {
  PlayToTheEndThroughTheRenderers(Joined(GetParam().first, GetParam().second));
}

INSTANTIATE_TEST_SUITE_P(
    Codecs, SampleBufferPlayerCodecChangeTest,
    ::testing::Values(
        std::pair<std::string, std::string>{"h264_high_bframes.mp4",
                                            "hevc_main10_bframes.mp4"},
        std::pair<std::string, std::string>{"hevc_main_bframes.mp4",
                                            "h264_high_bframes.mp4"}));

class SessionSpy {
 public:
  class Attachment final : public AudioSessionAttachment {
   public:
    explicit Attachment(SessionSpy& spy) : spy_(spy) {}
    Attachment(const Attachment&) = delete;
    Attachment& operator=(const Attachment&) = delete;
    ~Attachment() override { ++spy_.destroyed; }
    void SetPolicy(bool resume_after_interruption,
                   bool pause_on_route_loss) override {
      spy_.policies.emplace_back(resume_after_interruption,
                                 pause_on_route_loss);
    }

   private:
    SessionSpy& spy_;
  };

  [[nodiscard]] AudioSessionFactory Factory() {
    return [this](const AudioSessionConfig& config, PlaybackControl& control)
               -> absl::StatusOr<std::unique_ptr<AudioSessionAttachment>> {
      ++creations;
      received = config;
      playback = &control;
      if (!failure.ok()) {
        return failure;
      }
      return std::unique_ptr<AudioSessionAttachment>(
          std::make_unique<Attachment>(*this));
    };
  }

  int creations = 0;
  int destroyed = 0;
  AudioSessionConfig received;
  PlaybackControl* playback = nullptr;
  absl::Status failure;
  std::vector<std::pair<bool, bool>> policies;
};

std::vector<PlayerEvent> PlaybackRequests(const Recorder& recorder) {
  std::vector<PlayerEvent> requests;
  for (const PlayerEvent& event : recorder.events) {
    if (std::holds_alternative<PlaybackRequested>(event.detail)) {
      requests.push_back(event);
    }
  }
  return requests;
}

TEST(SampleBufferPlayerAudioSessionTest, AttachesOnlyWhenTheStreamsHaveAudio) {
  SessionSpy video_only;
  const Fixture without_audio(false, false, {}, true, video_only.Factory());
  EXPECT_EQ(video_only.creations, 0);
  SessionSpy with_audio;
  const Fixture fixture(true, false, {}, true, with_audio.Factory());
  EXPECT_EQ(with_audio.creations, 1);
  EXPECT_NE(with_audio.playback, nullptr);
}

TEST(SampleBufferPlayerAudioSessionTest, TheConfiguredSettingsReachTheFactory) {
  SessionSpy spy;
  const AudioSessionSettings settings{
      .manage = false,
      .category = AudioSessionCategory::kAmbient,
      .mode = AudioSessionMode::kSpokenAudio,
      .route_sharing_policy = RouteSharingPolicy::kDefault,
      .resume_after_interruption = false,
      .pause_on_route_loss = false};
  const Fixture fixture(true, false, {}, true, spy.Factory(), settings);
  EXPECT_EQ(spy.received, settings);
}

TEST(SampleBufferPlayerAudioSessionTest, IsPlayingFollowsThePlaybackRate) {
  SessionSpy spy;
  Fixture fixture(true, false, {}, true, spy.Factory());
  EXPECT_FALSE(spy.playback->IsPlaying());
  ASSERT_TRUE(fixture.player->SetPlaybackRate(1.0).ok());
  EXPECT_TRUE(spy.playback->IsPlaying());
  ASSERT_TRUE(fixture.player->SetPlaybackRate(0.0).ok());
  EXPECT_FALSE(spy.playback->IsPlaying());
}

TEST(SampleBufferPlayerAudioSessionTest, APauseAsksUmbraToPause) {
  SessionSpy spy;
  Fixture fixture(true, false, {}, true, spy.Factory());
  ASSERT_TRUE(fixture.player->SetPlaybackRate(1.0).ok());
  fixture.Run();
  spy.playback->Pause();
  EXPECT_FALSE(spy.playback->IsPlaying());
  fixture.Run();
  const std::vector<PlayerEvent> requests = PlaybackRequests(*fixture.recorder);
  ASSERT_EQ(requests.size(), 1U);
  EXPECT_EQ(requests[0].ticket, 1U);
  EXPECT_EQ(std::get<PlaybackRequested>(requests[0].detail).request,
            PlaybackRequest::kPause);
  EXPECT_FALSE(fixture.recorder->outside_scope);
}

TEST(SampleBufferPlayerAudioSessionTest, AResumeAsksUmbraToPlay) {
  SessionSpy spy;
  const Fixture fixture(true, false, {}, true, spy.Factory());
  spy.playback->Resume();
  EXPECT_TRUE(spy.playback->IsPlaying());
  fixture.Run();
  const std::vector<PlayerEvent> requests = PlaybackRequests(*fixture.recorder);
  ASSERT_EQ(requests.size(), 1U);
  EXPECT_EQ(std::get<PlaybackRequested>(requests[0].detail).request,
            PlaybackRequest::kResume);
}

TEST(SampleBufferPlayerAudioSessionTest,
     ARequestCarriesTheTicketOfItsDelivery) {
  SessionSpy spy;
  Fixture fixture(true, false, {}, true, spy.Factory());
  fixture.Seek(MediaTime::FromSeconds(1));
  spy.playback->Pause();
  fixture.Run();
  const std::vector<PlayerEvent> requests = PlaybackRequests(*fixture.recorder);
  ASSERT_EQ(requests.size(), 1U);
  EXPECT_EQ(requests[0].ticket, fixture.ticket_);
}

TEST(SampleBufferPlayerAudioSessionTest, AStoppedPlayerSendsNoRequest) {
  SessionSpy spy;
  Fixture fixture(true, false, {}, true, spy.Factory());
  spy.playback->Pause();
  ASSERT_TRUE(fixture.player->Stop().ok());
  fixture.Run();
  EXPECT_TRUE(PlaybackRequests(*fixture.recorder).empty());
  spy.playback->Resume();
  fixture.Run();
  EXPECT_TRUE(PlaybackRequests(*fixture.recorder).empty());
}

TEST(SampleBufferPlayerAudioSessionTest, LiveSettingsReachTheAttachment) {
  SessionSpy spy;
  Fixture fixture(true, false, {}, true, spy.Factory());
  AudioSessionSettings changed;
  changed.resume_after_interruption = false;
  changed.pause_on_route_loss = true;
  EXPECT_TRUE(fixture.player->SetAudioSessionSettings(changed).ok());
  EXPECT_EQ(spy.policies, (std::vector<std::pair<bool, bool>>{{false, true}}));
}

TEST(SampleBufferPlayerAudioSessionTest, ADestroyedPlayerReleasesTheSession) {
  SessionSpy spy;
  {
    const Fixture fixture(true, false, {}, true, spy.Factory());
    EXPECT_EQ(spy.destroyed, 0);
  }
  EXPECT_EQ(spy.destroyed, 1);
}

TEST(SampleBufferPlayerAudioSessionTest,
     AFailedAttachmentLeavesAWorkingPlayer) {
  SessionSpy spy;
  spy.failure = absl::UnavailableError("the session is busy");
  const Fixture fixture(true, false, {}, true, spy.Factory());
  EXPECT_EQ(spy.creations, 1);
  EXPECT_TRUE(fixture.player->SetPlaybackRate(1.0).ok());
  EXPECT_TRUE(fixture.player->SetAudioSessionSettings({}).ok());
  EXPECT_TRUE(spy.policies.empty());
}

INSTANTIATE_TEST_SUITE_P(Codecs, SampleBufferPlayerSystemTest,
                         ::testing::Values("h264_high_bframes.mp4",
                                           "hevc_main_bframes.mp4",
                                           "hevc_main10_bframes.mp4"));

}
}
