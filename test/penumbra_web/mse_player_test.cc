#include "penumbra/web/mse/mse_player.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "fake_media_source.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "penumbra/interface/callback_dispatcher.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/encryption_info.h"
#include "penumbra/interface/interface.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/interface/task_runner.h"
#include "penumbra/web/mse/media_source_driver.h"

namespace penumbra::web::test {
namespace {

using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::IsEmpty;
using ::testing::Not;

constexpr uint32_t kVideo = 1;
constexpr uint32_t kAudio = 2;

class ManualRunner final : public ControlTaskRunner {
 public:
  absl::Status PostTask(Task task,
                        [[maybe_unused]] absl::Duration delay) override {
    if (reject) {
      return absl::UnavailableError("runner is stopped");
    }
    tasks_.push_back(std::move(task));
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
  [[nodiscard]] size_t Pending() const { return tasks_.size(); }

  bool reject = false;

 private:
  std::deque<Task> tasks_;
};

class Recorder final : public PlayerCallbacks {
 public:
  absl::Status OnEvent(PlayerEvent event) override {
    outside_scope = outside_scope || !CallbackScope::IsActive();
    events.push_back(std::move(event));
    return next;
  }

  std::vector<PlayerEvent> events;
  absl::Status next = absl::OkStatus();
  bool outside_scope = false;
};

std::string Describe(const PlayerEvent& event) {
  if (const auto* needs = std::get_if<NeedsData>(&event.detail)) {
    return absl::StrCat("needs:", needs->track_id, ":", needs->max_samples);
  }
  if (const auto* state = std::get_if<StateChanged>(&event.detail)) {
    std::string name = "eos";
    if (state->state == PlayerState::kReady) {
      name = "ready";
    } else if (state->state == PlayerState::kPresenting) {
      name = "presenting";
    } else if (state->state == PlayerState::kStarved) {
      name = "starved";
    }
    if (state->track_id.has_value()) {
      absl::StrAppend(&name, ":", *state->track_id);
    }
    return name;
  }
  const auto& error = std::get<PortError>(event.detail);
  return absl::StrCat("error:", absl::StatusCodeToString(error.status.code()),
                      ":", static_cast<int>(error.category), ":",
                      static_cast<int>(error.recovery));
}

std::string Describe(const FakeCommand& command) {
  std::string text = command.name;
  if (command.name == "append") {
    absl::StrAppend(&text, ":", command.track_id,
                    command.media ? ":media" : ":init");
  } else if (command.name == "remove") {
    absl::StrAppend(&text, ":", command.track_id, ":",
                    command.start.InMicroseconds() / 1000, "-");
    if (command.end.is_infinite()) {
      absl::StrAppend(&text, "end");
    } else {
      absl::StrAppend(&text, command.end.InMicroseconds() / 1000);
    }
  } else if (command.name == "reset" || command.name == "current_time") {
    if (command.start.is_finite()) {
      absl::StrAppend(&text, ":", command.start.InMicroseconds() / 1000);
    }
  } else if (command.name == "rate" || command.name == "volume" ||
             command.name == "preserves_pitch") {
    absl::StrAppend(&text, ":", command.value);
  } else if (command.name == "change_type") {
    absl::StrAppend(&text, ":", command.text);
  }
  return text;
}

MediaTime Ms(int64_t milliseconds) {
  return MediaTime::FromMilliseconds(milliseconds);
}

Timestamp Stamp(int64_t milliseconds) {
  return {.value = milliseconds * 1000, .time_base = kMicrosecondTimeBase};
}

StreamConfig VideoStream(uint32_t id = kVideo,
                         std::string codec = "avc1.64001f") {
  StreamConfig config;
  config.info.track_id = id;
  config.info.codec = CodecId::kH264;
  config.info.codec_string = std::move(codec);
  config.info.format = VideoInfo{};
  config.output_mode = OutputMode::kPunchOut;
  return config;
}

StreamConfig AudioStream(uint32_t id = kAudio,
                         std::string codec = "mp4a.40.2") {
  StreamConfig config;
  config.info.track_id = id;
  config.info.codec = CodecId::kAac;
  config.info.codec_string = std::move(codec);
  config.info.format = AudioInfo{};
  return config;
}

std::vector<EncodedSample> Samples(uint32_t track, int64_t start_ms,
                                   int64_t duration_ms, size_t count = 1,
                                   size_t bytes = 100) {
  std::vector<EncodedSample> samples;
  const int64_t step = duration_ms / static_cast<int64_t>(count);
  for (size_t index = 0; index < count; ++index) {
    EncodedSample sample;
    sample.track_id = track;
    sample.data = SharedBytes::Adopt(std::vector<uint8_t>(bytes / count));
    sample.pts = Stamp(start_ms + (step * static_cast<int64_t>(index)));
    sample.dts = sample.pts;
    sample.duration = Stamp(step);
    sample.key_frame = index == 0;
    samples.push_back(std::move(sample));
  }
  return samples;
}

class MsePlayerTest : public ::testing::Test {
 protected:
  void TearDown() override {
    EXPECT_THAT(source_.Violations(), IsEmpty());
    EXPECT_FALSE(recorder_->outside_scope);
  }

  absl::Status TryCreate(std::vector<StreamConfig> streams,
                         PlayerConfig config = {}) {
    config.streams = std::move(streams);
    config.initial_ticket = ticket_;
    MsePlayerDependencies dependencies;
    dependencies.driver = source_.CreateDriver();
    dependencies.muxers = muxers_;
    dependencies.control = runner_;
    dependencies.now = [this] { return clock_; };
    dependencies.options = options_;
    auto created = CreateMsePlayer(config, recorder_, std::move(dependencies));
    if (!created.ok()) {
      return created.status();
    }
    player_ = *std::move(created);
    return absl::OkStatus();
  }

  void Create(std::vector<StreamConfig> streams = {VideoStream(),
                                                   AudioStream()}) {
    ASSERT_TRUE(TryCreate(std::move(streams)).ok());
    runner_->RunPending();
  }

  absl::Status Write(uint32_t track, int64_t start_ms, int64_t duration_ms,
                     size_t count = 1, size_t bytes = 100) {
    const std::vector<EncodedSample> samples =
        Samples(track, start_ms, duration_ms, count, bytes);
    return player_->WriteSamples(ticket_, track, samples);
  }

  void Fill(uint32_t track, int64_t start_ms, int64_t duration_ms,
            size_t bytes = 100) {
    ASSERT_TRUE(Write(track, start_ms, duration_ms, 1, bytes).ok());
    source_.Settle();
    runner_->RunPending();
  }

  void StartPresenting() {
    Fill(kVideo, 0, 4000);
    Fill(kAudio, 0, 4000);
    source_.Notify();
    ASSERT_TRUE(player_->SetPlaybackRate(1.0).ok());
    source_.Notify();
    static_cast<void>(Events());
    static_cast<void>(Commands());
  }

  std::vector<std::string> Events() {
    std::vector<std::string> described;
    for (const PlayerEvent& event : recorder_->events) {
      EXPECT_EQ(event.ticket, ticket_);
      described.push_back(Describe(event));
    }
    recorder_->events.clear();
    return described;
  }

  std::vector<std::string> States() {
    std::vector<std::string> states;
    for (std::string& event : Events()) {
      if (!event.starts_with("needs:")) {
        states.push_back(std::move(event));
      }
    }
    return states;
  }

  std::vector<std::string> Moves() {
    std::vector<std::string> moves;
    for (std::string& command : Commands()) {
      if (command.starts_with("current_time")) {
        moves.push_back(std::move(command));
      }
    }
    return moves;
  }

  std::vector<std::string> Commands() {
    std::vector<std::string> described;
    for (const FakeCommand& command : source_.TakeCommands()) {
      described.push_back(Describe(command));
    }
    return described;
  }

  [[nodiscard]] MediaTime Now() const {
    return player_->GetSnapshot()->media_time;
  }

  void DeliverElement(int32_t video_height, bool advancing = true) {
    ElementSnapshot snapshot;
    snapshot.epoch = ticket_;
    snapshot.observed_at = clock_;
    snapshot.current_time = Ms(1000);
    snapshot.ready_state = ElementReadyState::kHaveFutureData;
    snapshot.advancing = advancing;
    snapshot.total_video_frames = delivered_total_;
    snapshot.dropped_video_frames = delivered_dropped_;
    snapshot.video_height = video_height;
    source_.Deliver(snapshot);
  }

  void Steps(int32_t video_height, int count, uint64_t frames,
             uint64_t dropped) {
    for (int step = 0; step < count; ++step) {
      clock_ += absl::Seconds(1);
      delivered_total_ += frames;
      delivered_dropped_ += dropped;
      DeliverElement(video_height);
    }
  }

  [[nodiscard]] int32_t Overload() const {
    return player_->GetSnapshot()->output.overload_height;
  }

  uint64_t delivered_total_ = 0;
  uint64_t delivered_dropped_ = 0;

  absl::Duration clock_ = absl::Seconds(100);
  FakeMediaSource source_{&clock_};
  std::shared_ptr<FakeFragmentMuxerFactory> muxers_ =
      std::make_shared<FakeFragmentMuxerFactory>();
  std::shared_ptr<ManualRunner> runner_ = std::make_shared<ManualRunner>();
  std::shared_ptr<Recorder> recorder_ = std::make_shared<Recorder>();
  MsePlayerOptions options_;
  SeekTicket ticket_ = 7;
  std::unique_ptr<Player> player_;
};

TEST_F(MsePlayerTest, RejectsConfigurationsTheElementCannotPlay) {
  PlayerConfig version;
  version.api_version = kApiVersion + 1;
  EXPECT_EQ(TryCreate({VideoStream()}, version).code(),
            absl::StatusCode::kInvalidArgument);
  PlayerConfig fragments;
  fragments.input_mode = InputMode::kFragments;
  EXPECT_EQ(TryCreate({VideoStream()}, fragments).code(),
            absl::StatusCode::kUnimplemented);
  EXPECT_EQ(TryCreate({}).code(), absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(TryCreate({VideoStream(1), AudioStream(1)}).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(TryCreate({VideoStream(1), VideoStream(3)}).code(),
            absl::StatusCode::kUnimplemented);

  StreamConfig texture = VideoStream();
  texture.output_mode = OutputMode::kTexture;
  EXPECT_EQ(TryCreate({texture}).code(), absl::StatusCode::kUnimplemented);

  StreamConfig encrypted = VideoStream();
  encrypted.encryption_scheme = EncryptionScheme::kCenc;
  EXPECT_EQ(TryCreate({encrypted}).code(), absl::StatusCode::kUnimplemented);

  StreamConfig text;
  text.info.track_id = 3;
  text.info.format = TextInfo{};
  EXPECT_EQ(TryCreate({text}).code(), absl::StatusCode::kUnimplemented);

  StreamConfig unknown = VideoStream();
  unknown.info.codec = CodecId::kUnknown;
  EXPECT_EQ(TryCreate({unknown}).code(), absl::StatusCode::kUnimplemented);

  source_.unsupported_types.insert(FakeMimeType(VideoStream().info));
  EXPECT_EQ(TryCreate({VideoStream()}).code(),
            absl::StatusCode::kUnimplemented);

  ticket_ = 0;
  EXPECT_EQ(TryCreate({AudioStream()}).code(),
            absl::StatusCode::kInvalidArgument);

  runner_->RunPending();
  EXPECT_THAT(Events(), IsEmpty());
  EXPECT_THAT(Commands(), IsEmpty());
  EXPECT_EQ(recorder_.use_count(), 1);
}

TEST_F(MsePlayerTest, OpensOneBufferPerTrackOnTheBiasedDecodeTimeline) {
  options_.decode_bias = TimeDelta::FromSeconds(3);
  PlayerConfig config;
  config.preserves_pitch = false;
  config.timeline = {.duration = Ms(30000), .seekable = std::nullopt};
  ASSERT_TRUE(TryCreate({VideoStream(), AudioStream()}, config).ok());

  EXPECT_THAT(Commands(),
              ElementsAre("open", "timeline", "preserves_pitch:0", "rate:0"));
  EXPECT_EQ(source_.AppliedTimeline(), config.timeline);
  const OpenRequest& request = source_.Request();
  EXPECT_EQ(request.epoch, ticket_);
  EXPECT_EQ(request.timestamp_offset, TimeDelta::FromSeconds(-3));
  ASSERT_EQ(request.buffers.size(), 2U);
  EXPECT_EQ(request.buffers[0].track_id, kVideo);
  EXPECT_EQ(request.buffers[0].mime_type, "video/mp4; codecs=\"avc1.64001f\"");
  EXPECT_EQ(request.buffers[1].track_id, kAudio);
  EXPECT_EQ(request.buffers[1].mime_type, "audio/mp4; codecs=\"mp4a.40.2\"");
  ASSERT_EQ(muxers_->MutableState().created.size(), 2U);
  EXPECT_EQ(muxers_->MutableState().created[0].decode_bias,
            TimeDelta::FromSeconds(3));
}

TEST_F(MsePlayerTest, ANewTimelineWaitsForQueuedAppends) {
  Create();
  const Timeline updated{
      .duration = MediaTime::Unknown(),
      .seekable = TimeRange{.start = Ms(1000), .end = Ms(25000)}};
  ASSERT_TRUE(Write(kVideo, 0, 4000).ok());
  ASSERT_TRUE(Write(kAudio, 0, 4000).ok());
  ASSERT_TRUE(player_->SetTimeline(updated).ok());
  EXPECT_EQ(source_.AppliedTimeline(), Timeline{});
  source_.Settle(3);
  EXPECT_EQ(source_.AppliedTimeline(), Timeline{});
  source_.Settle(1);
  EXPECT_EQ(source_.AppliedTimeline(), updated);
}

TEST_F(MsePlayerTest, GrantsArePostedAfterCreationReturns) {
  options_.video_samples_per_grant = 12;
  options_.audio_samples_per_grant = 20;
  ASSERT_TRUE(TryCreate({VideoStream(), AudioStream()}).ok());
  EXPECT_THAT(Events(), IsEmpty());
  EXPECT_EQ(player_->GetSnapshot()->media_time, MediaTime::Zero());

  runner_->RunPending();
  EXPECT_THAT(Events(), ElementsAre("needs:1:12", "needs:2:20"));
  runner_->RunPending();
  EXPECT_THAT(Events(), IsEmpty());
}

TEST_F(MsePlayerTest, WriteConsumesTheWholeGrantAndAppendsInitialisationFirst) {
  Create();
  static_cast<void>(Events());
  static_cast<void>(Commands());

  EXPECT_TRUE(Write(kVideo, 0, 1000, 5).ok());
  EXPECT_THAT(Commands(), ElementsAre("append:1:init", "append:1:media"));
  EXPECT_EQ(Write(kVideo, 1000, 1000).code(),
            absl::StatusCode::kFailedPrecondition);

  runner_->RunPending();
  EXPECT_THAT(Events(), ElementsAre("needs:1:30"));
  EXPECT_TRUE(Write(kVideo, 1000, 1000).ok());
  EXPECT_THAT(Commands(), ElementsAre("append:1:media"));
}

TEST_F(MsePlayerTest, InvalidWritesKeepTheGrant) {
  Create();
  static_cast<void>(Events());

  EXPECT_EQ(Write(9, 0, 1000).code(), absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(player_->WriteSamples(ticket_, kVideo, {}).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(Write(kVideo, 0, 3100, 31).code(),
            absl::StatusCode::kInvalidArgument);

  std::vector<EncodedSample> foreign = Samples(kAudio, 0, 1000);
  EXPECT_EQ(player_->WriteSamples(ticket_, kVideo, foreign).code(),
            absl::StatusCode::kInvalidArgument);

  std::vector<EncodedSample> encrypted = Samples(kVideo, 0, 1000);
  encrypted[0].encryption = EncryptionInfo{};
  EXPECT_EQ(player_->WriteSamples(ticket_, kVideo, encrypted).code(),
            absl::StatusCode::kUnimplemented);

  muxers_->MutableState().next_media = absl::InvalidArgumentError("bad sample");
  EXPECT_EQ(Write(kVideo, 0, 1000).code(), absl::StatusCode::kInvalidArgument);
  muxers_->MutableState().next_initialization =
      absl::InternalError("no config");
  EXPECT_EQ(Write(kVideo, 0, 1000).code(), absl::StatusCode::kInternal);

  EXPECT_EQ(player_->WriteSamples(ticket_ + 1, kVideo, foreign).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_THAT(Commands(),
              ElementsAre("open", "timeline", "preserves_pitch:1", "rate:0"));

  EXPECT_TRUE(Write(kVideo, 0, 1000).ok());
  EXPECT_THAT(Commands(), ElementsAre("append:1:init", "append:1:media"));
}

TEST_F(MsePlayerTest, GrantsWaitForUnsettledSegments) {
  options_.max_unsettled_segments = 2;
  Create({VideoStream()});
  static_cast<void>(Events());

  ASSERT_TRUE(Write(kVideo, 0, 1000).ok());
  runner_->RunPending();
  EXPECT_THAT(Events(), ElementsAre("needs:1:30"));
  ASSERT_TRUE(Write(kVideo, 1000, 1000).ok());
  runner_->RunPending();
  EXPECT_THAT(Events(), IsEmpty());

  EXPECT_EQ(source_.Settle(2), 2U);
  EXPECT_THAT(Events(), ElementsAre("needs:1:30"));
  source_.Settle();
  EXPECT_THAT(Events(), IsEmpty());
}

TEST_F(MsePlayerTest, ConfigurationChangeStartsANewInitialisationSegment) {
  Create({VideoStream()});
  Fill(kVideo, 0, 1000);
  static_cast<void>(Commands());

  std::vector<EncodedSample> samples = Samples(kVideo, 1000, 3000, 3);
  samples[1].config_change =
      std::make_shared<const StreamInfo>(VideoStream().info);
  EXPECT_TRUE(player_->WriteSamples(ticket_, kVideo, samples).ok());
  EXPECT_THAT(Commands(),
              ElementsAre("append:1:media", "append:1:init", "append:1:media"));
  source_.Settle();
  EXPECT_THAT(source_.Buffered(kVideo),
              ElementsAre(BufferedRange{.start = Ms(0), .end = Ms(4000)}));
}

TEST_F(MsePlayerTest, ConfigurationChangeToAnotherTypeChangesTheBufferType) {
  Create({VideoStream()});
  Fill(kVideo, 0, 1000);
  static_cast<void>(Commands());
  static_cast<void>(Events());

  std::vector<EncodedSample> samples = Samples(kVideo, 1000, 1000);
  const StreamConfig hevc = VideoStream(kVideo, "hvc1.1.6.L93.B0");
  samples[0].config_change = std::make_shared<const StreamInfo>(hevc.info);

  source_.supports_change_type = false;
  EXPECT_EQ(player_->WriteSamples(ticket_, kVideo, samples).code(),
            absl::StatusCode::kUnimplemented);
  source_.supports_change_type = true;
  source_.unsupported_types.insert(FakeMimeType(hevc.info));
  EXPECT_EQ(player_->WriteSamples(ticket_, kVideo, samples).code(),
            absl::StatusCode::kUnimplemented);
  muxers_->MutableState().next_create = absl::UnimplementedError("no muxer");
  EXPECT_EQ(player_->WriteSamples(ticket_, kVideo, samples).code(),
            absl::StatusCode::kUnimplemented);
  EXPECT_THAT(Commands(), IsEmpty());

  const StreamInfo audio = AudioStream(kVideo).info;
  std::vector<EncodedSample> retyped = Samples(kVideo, 1000, 1000);
  retyped[0].config_change = std::make_shared<const StreamInfo>(audio);
  EXPECT_EQ(player_->WriteSamples(ticket_, kVideo, retyped).code(),
            absl::StatusCode::kInvalidArgument);

  source_.unsupported_types.clear();
  EXPECT_TRUE(player_->WriteSamples(ticket_, kVideo, samples).ok());
  EXPECT_THAT(Commands(),
              ElementsAre("change_type:video/mp4; codecs=\"hvc1.1.6.L93.B0\"",
                          "append:1:init", "append:1:media"));
}

TEST_F(MsePlayerTest, ReadyNeedsDataAtThePlayheadOnEveryTrack) {
  Create();
  static_cast<void>(Events());
  source_.Notify();
  EXPECT_THAT(Events(), IsEmpty());

  Fill(kVideo, 0, 4000);
  source_.Notify();
  EXPECT_THAT(Events(), ElementsAre("needs:1:30"));

  Fill(kAudio, 0, 4000);
  EXPECT_THAT(Events(), ElementsAre("needs:2:48"));
  source_.Notify();
  EXPECT_THAT(Events(), ElementsAre("ready"));
  source_.Notify();
  EXPECT_THAT(Events(), IsEmpty());
}

TEST_F(MsePlayerTest,
       ReadyFollowsTheLastSettledAppendWhenTheElementReportedFirst) {
  Create();
  ASSERT_TRUE(Write(kVideo, 0, 4000).ok());
  ASSERT_TRUE(Write(kAudio, 0, 4000).ok());
  ASSERT_EQ(source_.Settle(3), 3U);
  runner_->RunPending();
  static_cast<void>(Events());

  ElementSnapshot snapshot = source_.Snapshot();
  snapshot.epoch = ticket_;
  snapshot.ready_state = ElementReadyState::kHaveFutureData;
  source_.Deliver(snapshot);
  EXPECT_THAT(Events(), IsEmpty());

  source_.Settle();
  runner_->RunPending();
  EXPECT_THAT(Events(), Contains("ready"));
}

TEST_F(MsePlayerTest,
       LateStartMovesThePlayheadWhenTheLastAppendSettlesAfterTheSnapshot) {
  options_.gap_tolerance = TimeDelta::FromMilliseconds(500);
  Create();
  ASSERT_TRUE(Write(kVideo, 10000, 2000).ok());
  ASSERT_TRUE(Write(kAudio, 9980, 2000).ok());
  ASSERT_EQ(source_.Settle(3), 3U);
  source_.Notify();
  static_cast<void>(Commands());
  static_cast<void>(Events());

  source_.Settle();
  EXPECT_THAT(Commands(), Contains("current_time:10000"));
}

TEST_F(MsePlayerTest, PresentingFollowsTheElementAndUnderflowReportsStarved) {
  Create();
  Fill(kVideo, 0, 2000);
  Fill(kAudio, 0, 2000);
  source_.Notify();
  static_cast<void>(Events());
  static_cast<void>(Commands());

  ASSERT_TRUE(player_->SetPlaybackRate(1.5).ok());
  EXPECT_THAT(Commands(), ElementsAre("rate:1.5"));
  EXPECT_THAT(Events(), IsEmpty());
  source_.Notify();
  EXPECT_THAT(Events(), ElementsAre("presenting"));

  source_.Play(absl::Seconds(2));
  source_.Notify();
  EXPECT_THAT(States(), ElementsAre("starved"));
  EXPECT_EQ(Now(), Ms(2000));
  source_.Notify();
  EXPECT_THAT(States(), IsEmpty());

  Fill(kVideo, 2000, 2000);
  Fill(kAudio, 2000, 2000);
  EXPECT_THAT(States(), IsEmpty());
  source_.Notify();
  EXPECT_THAT(States(), ElementsAre("ready", "presenting"));
  EXPECT_THAT(Moves(), IsEmpty());

  ASSERT_TRUE(player_->SetPlaybackRate(0.0).ok());
  source_.Notify();
  EXPECT_THAT(Events(), ElementsAre("ready"));
}

TEST_F(MsePlayerTest, RecoveryAfterStarvationReportsReadyThenPresenting) {
  Create();
  StartPresenting();
  source_.Play(absl::Seconds(4));
  source_.Notify();
  ASSERT_THAT(States(), ElementsAre("starved"));

  ASSERT_TRUE(Write(kVideo, 4000, 2000).ok());
  ASSERT_TRUE(Write(kAudio, 4000, 2000).ok());
  ASSERT_EQ(source_.Settle(2), 2U);
  runner_->RunPending();
  source_.Notify();
  EXPECT_THAT(States(), ElementsAre("ready", "presenting"));
}

TEST_F(MsePlayerTest, AHoleBeyondToleranceInOneTrackStarvesAndWaitsForData) {
  options_.gap_tolerance = TimeDelta::FromMilliseconds(500);
  Create();
  Fill(kVideo, 0, 2000);
  Fill(kAudio, 0, 12000);
  source_.Notify();
  ASSERT_TRUE(player_->SetPlaybackRate(1.0).ok());
  source_.Notify();
  static_cast<void>(Events());
  static_cast<void>(Commands());
  Fill(kVideo, 8000, 4000);

  source_.Play(absl::Seconds(2));
  source_.Notify();
  EXPECT_THAT(States(), ElementsAre("starved"));
  EXPECT_THAT(Moves(), IsEmpty());
  EXPECT_EQ(Now(), Ms(2000));

  for (int round = 0; round < 3; ++round) {
    source_.Play(absl::Seconds(1));
    source_.Notify();
  }
  EXPECT_THAT(States(), IsEmpty());
  EXPECT_THAT(Moves(), IsEmpty());
  EXPECT_EQ(Now(), Ms(2000));

  Fill(kVideo, 2000, 6000);
  EXPECT_THAT(States(), IsEmpty());
  source_.Notify();
  EXPECT_THAT(States(), ElementsAre("ready", "presenting"));
  EXPECT_THAT(Moves(), IsEmpty());
}

TEST_F(MsePlayerTest, AHoleWithinToleranceIsCrossedWithoutStarving) {
  options_.gap_tolerance = TimeDelta::FromMilliseconds(500);
  Create();
  Fill(kVideo, 0, 2000);
  Fill(kAudio, 0, 12000);
  source_.Notify();
  ASSERT_TRUE(player_->SetPlaybackRate(1.0).ok());
  source_.Notify();
  Fill(kVideo, 2300, 6000);
  static_cast<void>(Events());
  static_cast<void>(Commands());

  source_.Play(absl::Seconds(2));
  source_.Notify();
  EXPECT_THAT(Moves(), ElementsAre("current_time:2300"));
  EXPECT_THAT(States(), Not(Contains("starved")));
  source_.Notify();
  EXPECT_THAT(States(), Not(Contains("starved")));
  EXPECT_EQ(Now(), Ms(2300));
}

TEST_F(MsePlayerTest, ASeekingElementIsNotStarved) {
  Create();
  StartPresenting();
  ElementSnapshot snapshot = source_.Snapshot();
  snapshot.epoch = ticket_;
  snapshot.advancing = false;
  snapshot.seeking = true;
  snapshot.ready_state = ElementReadyState::kHaveMetadata;
  source_.Deliver(snapshot);
  EXPECT_THAT(States(), ElementsAre("ready"));
}

TEST_F(MsePlayerTest, AnElementPausedWithDataIsReadyNotStarved) {
  Create();
  StartPresenting();
  ElementSnapshot snapshot = source_.Snapshot();
  snapshot.epoch = ticket_;
  snapshot.advancing = false;
  snapshot.ready_state = ElementReadyState::kHaveEnoughData;
  source_.Deliver(snapshot);
  EXPECT_THAT(States(), ElementsAre("ready"));
}

TEST_F(MsePlayerTest, AStarvedPlayerThatIsPausedBecomesReadyOnRecovery) {
  Create();
  StartPresenting();
  source_.Play(absl::Seconds(4));
  source_.Notify();
  ASSERT_THAT(States(), ElementsAre("starved"));
  ASSERT_TRUE(player_->SetPlaybackRate(0.0).ok());
  Fill(kVideo, 4000, 2000);
  Fill(kAudio, 4000, 2000);
  source_.Notify();
  const std::vector<std::string> events = States();
  EXPECT_THAT(events, Contains("ready"));
  EXPECT_THAT(events, Not(Contains("presenting")));
}

TEST_F(MsePlayerTest, ReadyAndPresentingArriveTogetherWhenAlreadyPlaying) {
  Create({VideoStream()});
  ASSERT_TRUE(player_->SetPlaybackRate(1.0).ok());
  Fill(kVideo, 0, 2000);
  static_cast<void>(Events());
  source_.Notify();
  EXPECT_THAT(Events(), ElementsAre("ready", "presenting"));
}

TEST_F(MsePlayerTest, MediaTimeExtrapolatesBetweenSnapshotsWhilePresenting) {
  options_.max_extrapolation = absl::Milliseconds(400);
  Create();
  StartPresenting();
  ASSERT_TRUE(player_->SetPlaybackRate(2.0).ok());
  source_.Notify();
  EXPECT_EQ(Now(), Ms(0));

  clock_ += absl::Milliseconds(100);
  EXPECT_EQ(Now(), Ms(200));
  clock_ += absl::Milliseconds(900);
  EXPECT_EQ(Now(), Ms(800));

  ASSERT_TRUE(player_->SetPlaybackRate(0.0).ok());
  clock_ += absl::Milliseconds(300);
  EXPECT_EQ(Now(), Ms(800));
}

TEST_F(MsePlayerTest, ExtrapolationStopsAtTheEndOfTheBufferedRange) {
  options_.max_extrapolation = absl::Seconds(5);
  Create({VideoStream()});
  Fill(kVideo, 0, 1000);
  ASSERT_TRUE(player_->SetPlaybackRate(1.0).ok());
  source_.Notify();
  clock_ += absl::Seconds(3);
  EXPECT_EQ(Now(), Ms(1000));
}

TEST_F(MsePlayerTest, FrameCountersRestartWithEachGeneration) {
  Create();
  StartPresenting();
  source_.total_video_frames = 100;
  source_.dropped_video_frames = 4;
  source_.corrupted_video_frames = 1;
  source_.Notify();
  FrameCounters frames = player_->GetSnapshot()->frames;
  EXPECT_EQ(frames.decoded, 96U);
  EXPECT_EQ(frames.dropped, 4U);
  EXPECT_EQ(frames.corrupted, 1U);

  ++ticket_;
  ASSERT_TRUE(player_->Seek(ticket_, Ms(500)).ok());
  frames = player_->GetSnapshot()->frames;
  EXPECT_EQ(frames.decoded, 0U);
  EXPECT_EQ(frames.dropped, 0U);

  source_.total_video_frames = 130;
  source_.dropped_video_frames = 5;
  source_.Notify();
  frames = player_->GetSnapshot()->frames;
  EXPECT_EQ(frames.decoded, 29U);
  EXPECT_EQ(frames.dropped, 1U);
  EXPECT_EQ(frames.corrupted, 0U);
}

TEST_F(MsePlayerTest, OutputStartsUnknownAndFollowsTheElementDisplayBox) {
  Create();
  StartPresenting();
  EXPECT_EQ(player_->GetSnapshot()->output, OutputConditions{});

  source_.display_width = 1280;
  source_.display_height = 720;
  source_.Notify();
  OutputConditions output = player_->GetSnapshot()->output;
  EXPECT_EQ(output.display_width, 1280);
  EXPECT_EQ(output.display_height, 720);
  EXPECT_EQ(output.overload_height, 0);

  source_.display_width = 640;
  source_.display_height = 360;
  source_.Notify();
  output = player_->GetSnapshot()->output;
  EXPECT_EQ(output.display_width, 640);
  EXPECT_EQ(output.display_height, 360);

  source_.display_width = 0;
  source_.display_height = 0;
  source_.Notify();
  EXPECT_EQ(player_->GetSnapshot()->output, OutputConditions{});
}

TEST_F(MsePlayerTest, AudioOnlyOutputDoesNotReportTheElementBox) {
  Create({AudioStream()});
  source_.display_width = 640;
  source_.display_height = 360;
  source_.Notify();
  EXPECT_EQ(player_->GetSnapshot()->output, OutputConditions{});
}

TEST_F(MsePlayerTest, AHalfKnownDisplayBoxIsReportedAsUnknown) {
  Create();
  StartPresenting();
  source_.display_width = 640;
  source_.display_height = 0;
  source_.Notify();
  EXPECT_EQ(player_->GetSnapshot()->output, OutputConditions{});
  source_.display_width = 0;
  source_.display_height = -3;
  source_.Notify();
  EXPECT_EQ(player_->GetSnapshot()->output, OutputConditions{});
}

TEST_F(MsePlayerTest,
       TheDisplayBoxSurvivesSeeksAndSnapshotsOfAnOlderGeneration) {
  Create();
  StartPresenting();
  source_.display_width = 800;
  source_.display_height = 450;
  source_.Notify();

  ++ticket_;
  ASSERT_TRUE(player_->Seek(ticket_, Ms(2000)).ok());
  EXPECT_EQ(player_->GetSnapshot()->output.display_width, 800);

  ElementSnapshot stale = source_.Snapshot();
  stale.epoch = ticket_ - 1;
  stale.display_width = 400;
  stale.display_height = 225;
  source_.Deliver(stale);
  EXPECT_EQ(player_->GetSnapshot()->output.display_width, 400);
  EXPECT_EQ(player_->GetSnapshot()->output.display_height, 225);
}

TEST_F(MsePlayerTest, TwentyPercentDroppedOverAWindowSetsTheOverloadHeight) {
  Create();
  StartPresenting();
  DeliverElement(1080);
  Steps(1080, 7, 30, 6);
  EXPECT_EQ(Overload(), 1080);
}

TEST_F(MsePlayerTest, FivePercentDroppedDoesNotSetTheOverloadHeight) {
  Create();
  StartPresenting();
  DeliverElement(1080);
  Steps(1080, 20, 60, 3);
  EXPECT_EQ(Overload(), 0);
}

TEST_F(MsePlayerTest, AWindowMustCompleteBeforeTheTriggerCanFire) {
  Create();
  StartPresenting();
  DeliverElement(1080);
  Steps(1080, 5, 30, 30);
  EXPECT_EQ(Overload(), 0);
  Steps(1080, 1, 30, 30);
  EXPECT_EQ(Overload(), 1080);
}

TEST_F(MsePlayerTest, ASecondFiringAtAHigherHeightLeavesTheOverloadHeight) {
  Create();
  StartPresenting();
  DeliverElement(1080);
  Steps(1080, 7, 30, 6);
  ASSERT_EQ(Overload(), 1080);
  DeliverElement(2160);
  Steps(2160, 7, 30, 6);
  EXPECT_EQ(Overload(), 1080);
}

TEST_F(MsePlayerTest, AFiringAtALowerHeightLowersTheOverloadHeight) {
  Create();
  StartPresenting();
  DeliverElement(1080);
  Steps(1080, 7, 30, 6);
  ASSERT_EQ(Overload(), 1080);
  DeliverElement(720);
  Steps(720, 7, 30, 6);
  EXPECT_EQ(Overload(), 720);
}

TEST_F(MsePlayerTest, ARepeatedFiringAtTheSameHeightKeepsTheValue) {
  Create();
  StartPresenting();
  DeliverElement(1080);
  Steps(1080, 20, 30, 6);
  EXPECT_EQ(Overload(), 1080);
}

TEST_F(MsePlayerTest, AChangeOfVideoHeightRestartsTheWindow) {
  Create();
  StartPresenting();
  DeliverElement(1080);
  Steps(1080, 4, 30, 30);
  Steps(720, 5, 30, 0);
  EXPECT_EQ(Overload(), 0);
  Steps(720, 3, 30, 0);
  EXPECT_EQ(Overload(), 0);
}

TEST_F(MsePlayerTest, SeekRestartsTheDropWindowAndKeepsTheOverloadHeight) {
  Create();
  StartPresenting();
  DeliverElement(1080);
  Steps(1080, 4, 30, 30);
  ++ticket_;
  ASSERT_TRUE(player_->Seek(ticket_, Ms(2000)).ok());
  DeliverElement(1080);
  Steps(1080, 4, 30, 30);
  EXPECT_EQ(Overload(), 0);
  Steps(1080, 3, 30, 30);
  EXPECT_EQ(Overload(), 1080);

  ++ticket_;
  ASSERT_TRUE(player_->Seek(ticket_, Ms(3000)).ok());
  EXPECT_EQ(Overload(), 1080);
}

TEST_F(MsePlayerTest, FlushRestartsTheDropWindowAndKeepsTheOverloadHeight) {
  Create();
  StartPresenting();
  DeliverElement(1080);
  Steps(1080, 4, 30, 30);
  ++ticket_;
  ASSERT_TRUE(player_->Flush(ticket_).ok());
  DeliverElement(1080);
  Steps(1080, 4, 30, 30);
  EXPECT_EQ(Overload(), 0);
  Steps(1080, 3, 30, 30);
  EXPECT_EQ(Overload(), 1080);

  ++ticket_;
  ASSERT_TRUE(player_->Flush(ticket_).ok());
  EXPECT_EQ(Overload(), 1080);
}

TEST_F(MsePlayerTest,
       ARateChangeRestartsTheDropWindowAndKeepsTheOverloadHeight) {
  Create();
  StartPresenting();
  DeliverElement(1080);
  Steps(1080, 4, 30, 30);
  ASSERT_TRUE(player_->SetPlaybackRate(2.0).ok());
  DeliverElement(1080);
  Steps(1080, 4, 30, 30);
  EXPECT_EQ(Overload(), 0);
  Steps(1080, 3, 30, 30);
  ASSERT_EQ(Overload(), 1080);
  ASSERT_TRUE(player_->SetPlaybackRate(1.0).ok());
  EXPECT_EQ(Overload(), 1080);
}

TEST_F(MsePlayerTest, DropsWhileThePlayheadIsNotAdvancingAreNotCounted) {
  Create();
  StartPresenting();
  DeliverElement(1080);
  Steps(1080, 2, 30, 0);
  for (int step = 0; step < 10; ++step) {
    clock_ += absl::Seconds(1);
    delivered_total_ += 30;
    delivered_dropped_ += 30;
    DeliverElement(1080, false);
  }
  clock_ += absl::Seconds(1);
  DeliverElement(1080);
  Steps(1080, 10, 30, 0);
  EXPECT_EQ(Overload(), 0);
}

TEST_F(MsePlayerTest, AResumeFromPauseDoesNotCountTheFramesOfThePause) {
  Create();
  StartPresenting();
  DeliverElement(1080);
  Steps(1080, 2, 30, 0);
  ASSERT_TRUE(player_->SetPlaybackRate(0.0).ok());
  delivered_total_ += 300;
  delivered_dropped_ += 300;
  DeliverElement(1080, false);
  ASSERT_TRUE(player_->SetPlaybackRate(1.0).ok());
  DeliverElement(1080);
  Steps(1080, 10, 30, 0);
  EXPECT_EQ(Overload(), 0);
}

TEST_F(MsePlayerTest, AnUnknownVideoHeightIsNeverAttributed) {
  Create();
  StartPresenting();
  DeliverElement(0);
  Steps(0, 20, 30, 30);
  EXPECT_EQ(Overload(), 0);
}

TEST_F(MsePlayerTest, TheDropThresholdsComeFromTheDecoderSettings) {
  PlayerConfig config;
  config.decoder.dropped_frames_max_percent = 30;
  config.decoder.dropped_frames_window_ms = 2000;
  ASSERT_TRUE(TryCreate({VideoStream(), AudioStream()}, config).ok());
  runner_->RunPending();
  StartPresenting();
  DeliverElement(1080);
  Steps(1080, 5, 30, 6);
  EXPECT_EQ(Overload(), 0);
  Steps(1080, 5, 30, 12);
  EXPECT_EQ(Overload(), 1080);
}

TEST_F(MsePlayerTest, SeekStartsANewGenerationFromEmptyBuffers) {
  Create();
  StartPresenting();
  ASSERT_TRUE(Write(kVideo, 4000, 1000).ok());
  static_cast<void>(Commands());
  static_cast<void>(Events());

  EXPECT_EQ(player_->Seek(ticket_, Ms(1000)).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(player_->Seek(ticket_ + 1, MediaTime::Unknown()).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(player_->Seek(ticket_ + 1, MediaTime::Infinite()).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_THAT(Commands(), IsEmpty());

  const SeekTicket stale = ticket_;
  ticket_ += 2;
  ASSERT_TRUE(player_->Seek(ticket_, Ms(9000)).ok());
  EXPECT_THAT(Commands(), ElementsAre("reset:9000"));
  EXPECT_EQ(Now(), Ms(9000));
  EXPECT_THAT(Events(), IsEmpty());

  const std::vector<EncodedSample> late = Samples(kVideo, 5000, 1000);
  EXPECT_TRUE(player_->WriteSamples(stale, kVideo, late).ok());
  EXPECT_TRUE(player_->EndOfStream(stale, kVideo).ok());
  EXPECT_THAT(Commands(), IsEmpty());

  source_.Settle();
  runner_->RunPending();
  EXPECT_THAT(Events(), ElementsAre("needs:1:30", "needs:2:48"));
  EXPECT_THAT(source_.Buffered(kVideo), IsEmpty());

  ASSERT_TRUE(Write(kVideo, 8000, 2000).ok());
  ASSERT_TRUE(Write(kAudio, 9000, 1000).ok());
  EXPECT_THAT(Commands(), ElementsAre("append:1:init", "append:1:media",
                                      "append:2:init", "append:2:media"));
  runner_->RunPending();
  static_cast<void>(Events());
  ElementSnapshot early = source_.Snapshot();
  early.ready_state = ElementReadyState::kHaveEnoughData;
  early.seeking = false;
  source_.Deliver(early);
  EXPECT_THAT(Events(), IsEmpty());
  source_.Settle();
  EXPECT_THAT(Events(), ElementsAre("ready"));
  source_.Notify();
  EXPECT_THAT(Events(), ElementsAre("presenting"));
  EXPECT_EQ(Now(), Ms(9000));
}

TEST_F(MsePlayerTest, ResultsFromBeforeASeekDoNotReachTheNewGeneration) {
  Create({VideoStream()});
  ASSERT_TRUE(Write(kVideo, 0, 1000).ok());
  const std::vector<FakeCommand> issued = source_.TakeCommands();
  ASSERT_GE(issued.size(), 2U);
  const uint64_t initialisation = issued[issued.size() - 2].operation;
  const uint64_t media = issued.back().operation;
  runner_->RunPending();
  static_cast<void>(Events());

  ++ticket_;
  ASSERT_TRUE(player_->Seek(ticket_, Ms(0)).ok());
  runner_->RunPending();
  static_cast<void>(Events());

  const std::vector<BufferedRange> stale = {{.start = Ms(0), .end = Ms(1000)}};
  source_.Deliver(OperationResult{.operation = initialisation,
                                  .track_id = kVideo,
                                  .outcome = OperationOutcome::kDone,
                                  .buffered = {}});
  source_.Deliver(OperationResult{.operation = media,
                                  .track_id = kVideo,
                                  .outcome = OperationOutcome::kDone,
                                  .buffered = stale});
  ElementSnapshot snapshot = source_.Snapshot();
  snapshot.ready_state = ElementReadyState::kHaveEnoughData;
  snapshot.seeking = false;
  source_.Deliver(snapshot);
  EXPECT_THAT(Events(), IsEmpty());
  EXPECT_THAT(Commands(), ElementsAre("reset:0"));
}

TEST_F(MsePlayerTest, SnapshotsFromAnOlderGenerationAreIgnored) {
  Create();
  StartPresenting();
  const ElementSnapshot before = source_.Snapshot();
  clock_ += absl::Milliseconds(50);

  ++ticket_;
  ASSERT_TRUE(player_->Seek(ticket_, Ms(30000)).ok());
  runner_->RunPending();
  static_cast<void>(Events());

  ElementSnapshot stale = before;
  stale.ready_state = ElementReadyState::kHaveEnoughData;
  stale.advancing = true;
  stale.ended = true;
  source_.Deliver(stale);
  EXPECT_EQ(Now(), Ms(30000));
  EXPECT_THAT(Events(), IsEmpty());
}

TEST_F(MsePlayerTest, TheSeekEpochNeedsAPositionNearTheTarget) {
  Create({VideoStream()});
  Fill(kVideo, 0, 4000);
  source_.Notify();
  ElementSnapshot old_position = source_.Snapshot();
  static_cast<void>(Events());
  ++ticket_;
  ASSERT_TRUE(player_->Seek(ticket_, Ms(42000)).ok());
  runner_->RunPending();
  static_cast<void>(Events());
  Fill(kVideo, 40000, 4000);
  static_cast<void>(Commands());

  old_position.epoch = ticket_;
  old_position.ready_state = ElementReadyState::kHaveEnoughData;
  old_position.advancing = true;
  old_position.ended = true;
  old_position.total_video_frames = 3;
  source_.Deliver(old_position);
  EXPECT_EQ(Now(), Ms(42000));
  EXPECT_EQ(player_->GetSnapshot()->frames.decoded, 3U);
  EXPECT_THAT(States(), IsEmpty());
  EXPECT_THAT(Moves(), IsEmpty());

  ElementSnapshot at_target = source_.Snapshot();
  at_target.ready_state = ElementReadyState::kHaveCurrentData;
  at_target.seeking = true;
  source_.Deliver(at_target);
  EXPECT_THAT(States(), IsEmpty());
  at_target.seeking = false;
  source_.Deliver(at_target);
  EXPECT_THAT(States(), ElementsAre("ready"));
  EXPECT_EQ(Now(), Ms(42000));
}

TEST_F(MsePlayerTest, ASeekClampedToTheEndOfTheMediaIsAdmitted) {
  Create({VideoStream()});
  ASSERT_TRUE(
      player_->SetTimeline({.duration = Ms(40000), .seekable = std::nullopt})
          .ok());
  Fill(kVideo, 0, 4000);
  source_.Notify();
  static_cast<void>(Events());
  ++ticket_;
  ASSERT_TRUE(player_->Seek(ticket_, Ms(42000)).ok());
  runner_->RunPending();
  static_cast<void>(Events());

  ElementSnapshot clamped = source_.Snapshot();
  clamped.current_time = Ms(40000);
  source_.Deliver(clamped);
  EXPECT_EQ(Now(), Ms(42000));
  clamped.ended = true;
  source_.Deliver(clamped);
  EXPECT_EQ(Now(), Ms(40000));
}

TEST_F(MsePlayerTest, FlushKeepsThePositionAndEmptiesTheBuffers) {
  Create();
  StartPresenting();
  source_.Play(absl::Seconds(1));
  source_.Notify();
  static_cast<void>(Events());
  ASSERT_TRUE(player_->SetPlaybackRate(0.0).ok());
  static_cast<void>(Commands());

  EXPECT_EQ(player_->Flush(ticket_).code(), absl::StatusCode::kInvalidArgument);
  ++ticket_;
  ASSERT_TRUE(player_->Flush(ticket_).ok());
  EXPECT_THAT(Commands(), ElementsAre("reset"));
  EXPECT_EQ(Now(), Ms(1000));

  runner_->RunPending();
  EXPECT_THAT(Events(), ElementsAre("needs:1:30", "needs:2:48"));
  ElementSnapshot after_flush = source_.Snapshot();
  after_flush.current_time = Ms(2000);
  source_.Deliver(after_flush);
  EXPECT_EQ(Now(), Ms(2000));
  source_.Notify();
  EXPECT_THAT(Events(), IsEmpty());

  Fill(kVideo, 0, 4000);
  Fill(kAudio, 0, 4000);
  static_cast<void>(Events());
  source_.Notify();
  EXPECT_THAT(Events(), ElementsAre("ready"));
  EXPECT_EQ(Now(), Ms(1000));
}

TEST_F(MsePlayerTest, LeadingGapWithinToleranceMovesThePlayhead) {
  options_.gap_tolerance = TimeDelta::FromMilliseconds(500);
  Create();
  static_cast<void>(Commands());
  Fill(kVideo, 80, 2000);
  source_.Notify();
  EXPECT_THAT(Commands(), ElementsAre("append:1:init", "append:1:media"));

  Fill(kAudio, 40, 2000);
  EXPECT_THAT(Commands(), Contains("current_time:80"));
  static_cast<void>(Events());

  source_.Notify();
  EXPECT_THAT(Commands(), IsEmpty());
  EXPECT_THAT(Events(), ElementsAre("ready"));
  EXPECT_EQ(Now(), Ms(80));
}

TEST_F(MsePlayerTest, GapBeyondToleranceIsLeftToTheEngine) {
  options_.gap_tolerance = TimeDelta::FromMilliseconds(500);
  Create();
  Fill(kVideo, 800, 2000);
  Fill(kAudio, 0, 2000);
  static_cast<void>(Commands());
  static_cast<void>(Events());
  source_.Notify();
  EXPECT_THAT(Commands(), IsEmpty());
  EXPECT_THAT(Events(), IsEmpty());
}

TEST_F(MsePlayerTest, StreamStartingLongAfterZeroMovesThePlayheadOnceBuffered) {
  options_.gap_tolerance = TimeDelta::FromMilliseconds(500);
  Create();
  static_cast<void>(Commands());
  Fill(kVideo, 10000, 2000);
  source_.Notify();
  EXPECT_THAT(Commands(), ElementsAre("append:1:init", "append:1:media"));

  Fill(kAudio, 9980, 2000);
  EXPECT_THAT(Commands(), Contains("current_time:10000"));
  static_cast<void>(Events());

  source_.Notify();
  EXPECT_THAT(Commands(), IsEmpty());
  EXPECT_THAT(Events(), ElementsAre("ready"));
  EXPECT_EQ(Now(), Ms(10000));
}

TEST_F(MsePlayerTest, LateStartWaitsUntilEveryTrackHasData) {
  options_.gap_tolerance = TimeDelta::FromMilliseconds(500);
  Create();
  static_cast<void>(Commands());
  Fill(kVideo, 10000, 2000);
  static_cast<void>(Commands());
  static_cast<void>(Events());
  source_.Notify();
  EXPECT_THAT(Commands(), IsEmpty());
  EXPECT_THAT(Events(), IsEmpty());
}

TEST_F(MsePlayerTest, EndOfStreamWaitsForEveryTrackAndTheElement) {
  Create();
  StartPresenting();

  EXPECT_TRUE(player_->EndOfStream(ticket_, kVideo).ok());
  EXPECT_EQ(player_->EndOfStream(ticket_, kVideo).code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(Write(kVideo, 4000, 1000).code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(player_->EndOfStream(ticket_, 9).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(player_->EndOfStream(ticket_ + 1, kAudio).code(),
            absl::StatusCode::kInvalidArgument);
  runner_->RunPending();
  EXPECT_THAT(Commands(), IsEmpty());

  ASSERT_TRUE(Write(kAudio, 4000, 500).ok());
  runner_->RunPending();
  EXPECT_THAT(Events(), ElementsAre("needs:2:48"));
  EXPECT_TRUE(player_->EndOfStream(ticket_, kAudio).ok());
  runner_->RunPending();
  EXPECT_THAT(Commands(), ElementsAre("append:2:media"));

  source_.Settle();
  EXPECT_THAT(Commands(), ElementsAre("end_of_stream"));
  EXPECT_THAT(Events(), IsEmpty());

  source_.Play(absl::Seconds(3));
  source_.Notify();
  EXPECT_THAT(Events(), IsEmpty());
  source_.Play(absl::Seconds(3));
  source_.Notify();
  EXPECT_THAT(Events(), ElementsAre("eos:1", "eos:2", "eos"));
  EXPECT_EQ(Now(), Ms(4500));
  source_.Notify();
  runner_->RunPending();
  EXPECT_THAT(Events(), IsEmpty());
}

TEST_F(MsePlayerTest, EndOfStreamWithoutMediaDrainsAtOnce) {
  Create();
  static_cast<void>(Events());
  static_cast<void>(Commands());
  EXPECT_TRUE(player_->EndOfStream(ticket_, kVideo).ok());
  EXPECT_TRUE(player_->EndOfStream(ticket_, kAudio).ok());
  EXPECT_THAT(Events(), IsEmpty());
  runner_->RunPending();
  EXPECT_THAT(Commands(), ElementsAre("end_of_stream"));
  EXPECT_THAT(Events(), ElementsAre("eos:1", "eos:2", "eos"));
}

TEST_F(MsePlayerTest, SeekAfterTheEndReopensTheStream) {
  Create({VideoStream()});
  Fill(kVideo, 0, 1000);
  ASSERT_TRUE(player_->EndOfStream(ticket_, kVideo).ok());
  runner_->RunPending();
  ASSERT_TRUE(player_->SetPlaybackRate(1.0).ok());
  source_.Play(absl::Seconds(2));
  source_.Notify();
  ASSERT_THAT(Events(), Contains("eos"));
  static_cast<void>(Commands());

  ++ticket_;
  ASSERT_TRUE(player_->Seek(ticket_, Ms(0)).ok());
  runner_->RunPending();
  EXPECT_THAT(Events(), ElementsAre("needs:1:30"));
  Fill(kVideo, 0, 1000);
  static_cast<void>(Events());
  source_.Notify();
  EXPECT_THAT(Events(), ElementsAre("ready", "presenting"));
}

TEST_F(MsePlayerTest, RejectsAnEvictionStepThatCannotAdvance) {
  options_.eviction_step = TimeDelta::Zero();
  EXPECT_EQ(TryCreate({VideoStream()}).code(),
            absl::StatusCode::kInvalidArgument);
}

TEST_F(MsePlayerTest, BackBufferIsEvictedAtARandomAccessPoint) {
  options_.back_buffer_goal = TimeDelta::FromSeconds(10);
  options_.eviction_step = TimeDelta::FromSeconds(2);
  Create();
  for (int64_t start = 0; start < 24000; start += 6000) {
    Fill(kVideo, start, 6000);
    Fill(kAudio, start, 6000);
  }
  ASSERT_TRUE(player_->SetPlaybackRate(1.0).ok());
  source_.Notify();
  static_cast<void>(Commands());

  source_.Play(absl::Seconds(11));
  source_.Notify();
  EXPECT_THAT(Commands(), IsEmpty());

  source_.Play(absl::Seconds(6));
  source_.Notify();
  EXPECT_THAT(Commands(), ElementsAre("remove:1:0-6000", "remove:2:0-7000"));
  source_.Notify();
  EXPECT_THAT(Commands(), IsEmpty());

  source_.Settle();
  EXPECT_THAT(source_.Buffered(kVideo),
              ElementsAre(BufferedRange{.start = Ms(6000), .end = Ms(24000)}));
  source_.Play(absl::Seconds(1));
  source_.Notify();
  EXPECT_THAT(Commands(), IsEmpty());
}

TEST_F(MsePlayerTest, QuotaFailureEvictsBehindThePlayheadAndRetriesInOrder) {
  options_.back_buffer_goal = TimeDelta::FromSeconds(30);
  options_.max_unsettled_segments = 3;
  source_.quota_bytes[kVideo] = 2500;
  Create({VideoStream()});
  Fill(kVideo, 0, 2000, 1000);
  Fill(kVideo, 2000, 2000, 1000);
  ASSERT_TRUE(player_->SetPlaybackRate(1.0).ok());
  source_.Notify();
  source_.Play(absl::Seconds(3));
  source_.Notify();
  static_cast<void>(Events());
  static_cast<void>(Commands());

  ASSERT_TRUE(Write(kVideo, 4000, 2000, 1, 1000).ok());
  runner_->RunPending();
  ASSERT_TRUE(Write(kVideo, 6000, 2000, 1, 1000).ok());
  runner_->RunPending();
  EXPECT_THAT(Events(), ElementsAre("needs:1:30", "needs:1:30"));
  static_cast<void>(Commands());

  source_.Settle();
  EXPECT_THAT(Events(), ElementsAre("error:RESOURCE_EXHAUSTED:1:0"));
  EXPECT_THAT(Commands(), ElementsAre("remove:1:0-2000"));

  ASSERT_TRUE(Write(kVideo, 8000, 2000, 1, 1000).ok());
  runner_->RunPending();
  EXPECT_THAT(Commands(), IsEmpty());
  EXPECT_THAT(Events(), IsEmpty());

  EXPECT_EQ(source_.Settle(1), 1U);
  EXPECT_THAT(Commands(), ElementsAre("append:1:media", "append:1:media",
                                      "append:1:media"));
  source_.Settle();
  EXPECT_THAT(source_.Buffered(kVideo),
              ElementsAre(BufferedRange{.start = Ms(2000), .end = Ms(6000)}));
  EXPECT_THAT(Events(),
              ElementsAre("needs:1:30", "error:RESOURCE_EXHAUSTED:1:0"));
  EXPECT_THAT(Commands(), IsEmpty());

  source_.Play(absl::Seconds(2));
  source_.Notify();
  EXPECT_THAT(Commands(), ElementsAre("remove:1:2000-4000"));
  source_.Settle();
  source_.Settle();
  EXPECT_THAT(source_.Buffered(kVideo),
              ElementsAre(BufferedRange{.start = Ms(4000), .end = Ms(8000)}));
  EXPECT_THAT(Events(), ElementsAre("error:RESOURCE_EXHAUSTED:1:0"));
}

TEST_F(MsePlayerTest, QuotaFailureWithNothingBufferedIsFatal) {
  source_.quota_bytes[kAudio] = 50;
  Create({AudioStream()});
  static_cast<void>(Events());
  ASSERT_TRUE(Write(kAudio, 0, 1000, 1, 400).ok());
  source_.Settle();
  EXPECT_THAT(Events(),
              ElementsAre("needs:2:48", "error:RESOURCE_EXHAUSTED:1:0",
                          "error:RESOURCE_EXHAUSTED:1:2"));
  runner_->RunPending();
  EXPECT_THAT(Events(), IsEmpty());
}

TEST_F(MsePlayerTest, DrainedBufferIsReleasedBeforeGivingUpOnQuota) {
  options_.back_buffer_goal = TimeDelta::FromSeconds(30);
  source_.quota_bytes[kVideo] = 1500;
  Create({VideoStream()});
  Fill(kVideo, 0, 2000, 1000);
  ASSERT_TRUE(player_->SetPlaybackRate(1.0).ok());
  source_.Notify();
  source_.Play(absl::Seconds(2));
  source_.Notify();
  static_cast<void>(Events());
  static_cast<void>(Commands());

  ASSERT_TRUE(Write(kVideo, 2000, 2000, 1, 1000).ok());
  source_.Settle(1);
  EXPECT_THAT(Events(), ElementsAre("error:RESOURCE_EXHAUSTED:1:0"));
  EXPECT_THAT(Commands(), ElementsAre("append:1:media", "remove:1:0-2000"));
  source_.Settle();
  source_.Settle();
  EXPECT_THAT(source_.Buffered(kVideo),
              ElementsAre(BufferedRange{.start = Ms(2000), .end = Ms(4000)}));
  EXPECT_THAT(Events(), ElementsAre("needs:1:30"));
}

TEST_F(MsePlayerTest, StreamingPauseHoldsGrants) {
  Create({VideoStream()});
  static_cast<void>(Events());
  source_.SetStreaming(false);
  ASSERT_TRUE(Write(kVideo, 0, 1000).ok());
  source_.Settle();
  runner_->RunPending();
  EXPECT_THAT(Events(), IsEmpty());

  source_.SetStreaming(true);
  EXPECT_THAT(Events(), ElementsAre("needs:1:30"));
}

TEST_F(MsePlayerTest, UserAgentEvictionAheadOfThePlayheadAsksForRecreation) {
  Create({VideoStream()});
  Fill(kVideo, 0, 6000);
  Fill(kVideo, 6000, 6000);
  Fill(kVideo, 12000, 6000);
  ASSERT_TRUE(player_->SetPlaybackRate(1.0).ok());
  source_.Notify();
  source_.Play(absl::Seconds(7));
  source_.Notify();
  static_cast<void>(Events());

  source_.EvictByUserAgent(kVideo, Ms(0), Ms(6000));
  EXPECT_THAT(Events(), IsEmpty());

  source_.EvictByUserAgent(kVideo, Ms(12000), Ms(18000));
  EXPECT_THAT(Events(), ElementsAre("error:DATA_LOSS:1:1"));
  source_.EvictByUserAgent(kVideo, Ms(6000), Ms(12000));
  EXPECT_THAT(Events(), IsEmpty());
}

TEST_F(MsePlayerTest, BufferRemovalBeyondANewDurationIsExpected) {
  Create({VideoStream()});
  Fill(kVideo, 0, 6000);
  Fill(kVideo, 6000, 6000);
  source_.Notify();
  static_cast<void>(Events());

  ASSERT_TRUE(
      player_->SetTimeline({.duration = Ms(6000), .seekable = std::nullopt})
          .ok());
  source_.TrimByDriver(kVideo, Ms(6000));
  EXPECT_THAT(Events(), IsEmpty());
}

TEST_F(MsePlayerTest, ATrimStaysExpectedAfterANewerLongerDuration) {
  Create({VideoStream()});
  Fill(kVideo, 0, 6000);
  Fill(kVideo, 6000, 6000);
  source_.Notify();
  static_cast<void>(Events());

  ASSERT_TRUE(
      player_->SetTimeline({.duration = Ms(6000), .seekable = std::nullopt})
          .ok());
  ASSERT_TRUE(
      player_->SetTimeline({.duration = Ms(12000), .seekable = std::nullopt})
          .ok());
  source_.TrimByDriver(kVideo, Ms(6000));
  EXPECT_THAT(Events(), IsEmpty());

  source_.EvictByUserAgent(kVideo, Ms(0), Ms(6000));
  EXPECT_THAT(Events(), ElementsAre("error:DATA_LOSS:1:1"));
}

TEST_F(MsePlayerTest, ElementErrorsMapToPortErrors) {
  Create({VideoStream()});
  static_cast<void>(Events());
  source_.RaiseError({.kind = ElementErrorKind::kPlaybackNotAllowed,
                      .message = "user activation is required"});
  EXPECT_THAT(Events(), ElementsAre("error:PERMISSION_DENIED:3:0"));

  ASSERT_TRUE(Write(kVideo, 0, 1000).ok());
  source_.Settle();
  EXPECT_THAT(Events(), ElementsAre("needs:1:30"));

  source_.RaiseError(
      {.kind = ElementErrorKind::kDecode, .message = "decode failed"});
  EXPECT_THAT(Events(), ElementsAre("error:DATA_LOSS:0:1"));
  source_.RaiseError(
      {.kind = ElementErrorKind::kNotSupported, .message = "unsupported"});
  EXPECT_THAT(Events(), IsEmpty());
}

TEST_F(MsePlayerTest, UnsupportedAndClosedSourcesReportTheirOwnCategories) {
  Create({VideoStream()});
  static_cast<void>(Events());
  source_.RaiseError(
      {.kind = ElementErrorKind::kNotSupported, .message = "unsupported"});
  EXPECT_THAT(Events(), ElementsAre("error:UNIMPLEMENTED:2:2"));
  player_.reset();
  recorder_->events.clear();

  FakeMediaSource second(&clock_);
  MsePlayerDependencies dependencies;
  dependencies.driver = second.CreateDriver();
  dependencies.muxers = muxers_;
  dependencies.control = runner_;
  dependencies.now = [this] { return clock_; };
  PlayerConfig config;
  config.streams = {VideoStream()};
  config.initial_ticket = ticket_;
  auto created = CreateMsePlayer(config, recorder_, std::move(dependencies));
  ASSERT_TRUE(created.ok());
  second.RaiseError(
      {.kind = ElementErrorKind::kSourceClosed, .message = "detached"});
  EXPECT_THAT(Events(), ElementsAre("error:UNAVAILABLE:1:1"));
  EXPECT_TRUE((*created)->Stop().ok());
  EXPECT_THAT(second.Violations(), IsEmpty());
}

TEST_F(MsePlayerTest, AfterAFailureWritesAreAcceptedAndDropped) {
  Create({VideoStream()});
  static_cast<void>(Events());
  static_cast<void>(Commands());
  source_.fail_next_append = true;
  ASSERT_TRUE(Write(kVideo, 0, 1000).ok());
  runner_->RunPending();
  ASSERT_THAT(Events(), ElementsAre("needs:1:30"));
  source_.Settle(1);
  EXPECT_THAT(Events(), ElementsAre("error:DATA_LOSS:0:1"));
  static_cast<void>(Commands());

  EXPECT_TRUE(Write(kVideo, 1000, 1000).ok());
  EXPECT_EQ(Write(kVideo, 2000, 1000).code(),
            absl::StatusCode::kFailedPrecondition);
  source_.Settle();
  runner_->RunPending();
  EXPECT_THAT(Commands(), IsEmpty());
  EXPECT_THAT(Events(), IsEmpty());
}

TEST_F(MsePlayerTest, ControlsAreValidatedAndForwarded) {
  Create();
  static_cast<void>(Commands());
  EXPECT_EQ(player_->SetPlaybackRate(-1.0).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(player_->SetVolume(1.5).code(), absl::StatusCode::kInvalidArgument);
  EXPECT_TRUE(player_->SetVolume(0.25).ok());
  EXPECT_TRUE(player_->SetPreservesPitch(false).ok());
  EXPECT_THAT(Commands(), ElementsAre("volume:0.25", "preserves_pitch:0"));

  EXPECT_TRUE(player_->SetBounds(kVideo, {.width = 640, .height = 360}).ok());
  EXPECT_EQ(player_->SetBounds(kAudio, {}).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(player_->SetBounds(kVideo, {.width = -1}).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(player_->GetCurrentFrame(kVideo).status().code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(player_->WriteFragment(ticket_, kVideo, {}).code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_THAT(Commands(), IsEmpty());
}

TEST_F(MsePlayerTest, StopIsTerminalAndSilencesTheDriver) {
  Create();
  Fill(kVideo, 0, 1000);
  ASSERT_TRUE(Write(kVideo, 1000, 1000).ok());
  static_cast<void>(Events());
  static_cast<void>(Commands());

  EXPECT_TRUE(player_->Stop().ok());
  EXPECT_TRUE(player_->Stop().ok());
  EXPECT_THAT(Commands(), ElementsAre("close"));
  EXPECT_TRUE(source_.Closed());
  EXPECT_EQ(recorder_.use_count(), 1);

  runner_->RunPending();
  EXPECT_THAT(Events(), IsEmpty());
  EXPECT_EQ(Write(kVideo, 2000, 1000).code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(player_->EndOfStream(ticket_, kVideo).code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(player_->Seek(ticket_ + 1, Ms(0)).code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(player_->Flush(ticket_ + 1).code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(player_->SetPlaybackRate(1.0).code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(player_->GetSnapshot().status().code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_THAT(Commands(), IsEmpty());
}

TEST_F(MsePlayerTest, DestructionWithQueuedWorkIsSafe) {
  ASSERT_TRUE(TryCreate({VideoStream()}).ok());
  EXPECT_EQ(runner_->Pending(), 1U);
  player_.reset();
  EXPECT_TRUE(source_.Closed());
  runner_->RunPending();
  EXPECT_THAT(Events(), IsEmpty());
}

TEST_F(MsePlayerTest, CallbackDeliveryFailureStopsFurtherGrants) {
  recorder_->next = absl::AbortedError("the receiver is gone");
  ASSERT_TRUE(TryCreate({VideoStream(), AudioStream()}).ok());
  runner_->RunPending();
  EXPECT_THAT(Events(), ElementsAre("needs:1:30"));
  recorder_->next = absl::OkStatus();
  source_.Notify();
  runner_->RunPending();
  EXPECT_THAT(Events(), IsEmpty());
}

class MsePlayerTruncationTest : public MsePlayerTest {
 protected:
  void StartFourSeconds() {
    Create();
    for (int64_t start = 0; start < 4000; start += 1000) {
      Fill(kVideo, start, 1000);
      Fill(kAudio, start, 1000);
    }
    source_.Notify();
    ASSERT_TRUE(player_->SetPlaybackRate(1.0).ok());
    source_.Notify();
    source_.Play(absl::Seconds(1));
    source_.Notify();
    static_cast<void>(Events());
    static_cast<void>(Commands());
  }

  absl::Status WriteReplacement(uint32_t track, int64_t start_ms,
                                int64_t duration_ms, StreamConfig stream) {
    std::vector<EncodedSample> samples = Samples(track, start_ms, duration_ms);
    samples.front().config_change =
        std::make_shared<const StreamInfo>(std::move(stream.info));
    return player_->WriteSamples(ticket_, track, samples);
  }
};

TEST_F(MsePlayerTruncationTest, TheGuardIsTheLimitTheWebPortDeclares) {
  EXPECT_EQ(MsePlayerOptions{}.truncation_guard, TimeDelta::FromSeconds(1));
  options_.truncation_guard = TimeDelta::FromMilliseconds(-1);
  EXPECT_EQ(TryCreate({VideoStream()}).code(),
            absl::StatusCode::kInvalidArgument);
  options_.truncation_guard = TimeDelta::Infinite();
  EXPECT_EQ(TryCreate({VideoStream()}).code(),
            absl::StatusCode::kInvalidArgument);
}

TEST_F(MsePlayerTruncationTest, RejectionsChangeNothing) {
  StartFourSeconds();
  ASSERT_EQ(Now(), Ms(1000));

  EXPECT_EQ(player_->TruncateTrack(ticket_ + 1, kVideo, Ms(3000)).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(player_->TruncateTrack(ticket_, 9, Ms(3000)).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(
      player_->TruncateTrack(ticket_, kVideo, MediaTime::Unknown()).code(),
      absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(
      player_->TruncateTrack(ticket_, kVideo, MediaTime::Infinite()).code(),
      absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(player_->TruncateTrack(ticket_, kVideo, Ms(1999)).code(),
            absl::StatusCode::kOutOfRange);
  EXPECT_EQ(player_->TruncateTrack(ticket_, kVideo, Ms(0)).code(),
            absl::StatusCode::kOutOfRange);
  EXPECT_TRUE(player_->TruncateTrack(ticket_ - 1, kVideo, Ms(0)).ok());

  runner_->RunPending();
  EXPECT_THAT(Commands(), IsEmpty());
  EXPECT_THAT(Events(), IsEmpty());
  EXPECT_TRUE(Write(kVideo, 4000, 1000).ok());
}

TEST_F(MsePlayerTruncationTest,
       ATruncatedTrackCannotRestartAfterItsEndWasReported) {
  Create({VideoStream()});
  Fill(kVideo, 0, 1000);
  ASSERT_TRUE(player_->EndOfStream(ticket_, kVideo).ok());
  runner_->RunPending();
  ASSERT_TRUE(player_->SetPlaybackRate(1.0).ok());
  source_.Play(absl::Seconds(2));
  source_.Notify();
  ASSERT_THAT(Events(), Contains("eos"));
  EXPECT_EQ(player_->TruncateTrack(ticket_, kVideo, Ms(5000)).code(),
            absl::StatusCode::kFailedPrecondition);
}

TEST_F(MsePlayerTruncationTest, AStoppedPlayerCannotTruncate) {
  StartFourSeconds();
  ASSERT_TRUE(player_->Stop().ok());
  EXPECT_EQ(player_->TruncateTrack(ticket_, kVideo, Ms(3000)).code(),
            absl::StatusCode::kFailedPrecondition);
}

TEST_F(MsePlayerTruncationTest, RemovesTheTrackFromThePositionAndAsksForData) {
  StartFourSeconds();
  const MediaTime before = Now();

  ASSERT_TRUE(player_->TruncateTrack(ticket_, kVideo, Ms(2000)).ok());
  EXPECT_THAT(Commands(), ElementsAre("remove:1:2000-end"));
  EXPECT_EQ(Write(kVideo, 4000, 1000).code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_THAT(Events(), IsEmpty());

  runner_->RunPending();
  EXPECT_THAT(Events(), ElementsAre("needs:1:30"));
  source_.Settle();
  EXPECT_THAT(source_.Buffered(kVideo),
              ElementsAre(BufferedRange{.start = Ms(0), .end = Ms(2000)}));
  EXPECT_THAT(source_.Buffered(kAudio),
              ElementsAre(BufferedRange{.start = Ms(0), .end = Ms(4000)}));
  EXPECT_EQ(Now(), before);
  EXPECT_THAT(Events(), IsEmpty());
  EXPECT_THAT(Commands(), IsEmpty());
}

TEST_F(MsePlayerTruncationTest, TheOtherTrackKeepsItsGrantAndItsMedia) {
  StartFourSeconds();
  ASSERT_TRUE(player_->TruncateTrack(ticket_, kVideo, Ms(2000)).ok());
  runner_->RunPending();
  static_cast<void>(Commands());

  EXPECT_TRUE(Write(kAudio, 4000, 1000).ok());
  EXPECT_THAT(Commands(), ElementsAre("append:2:media"));
}

TEST_F(MsePlayerTruncationTest, TheReplacementStartsANewFragment) {
  StartFourSeconds();
  ASSERT_TRUE(player_->TruncateTrack(ticket_, kVideo, Ms(2000)).ok());
  runner_->RunPending();
  source_.Settle();
  static_cast<void>(Commands());
  const size_t created = muxers_->MutableState().created.size();

  ASSERT_TRUE(WriteReplacement(kVideo, 2000, 1000, VideoStream()).ok());
  EXPECT_THAT(Commands(), ElementsAre("append:1:init", "append:1:media"));
  EXPECT_EQ(muxers_->MutableState().created.size(), created + 1);
  source_.Settle();
  EXPECT_THAT(source_.Buffered(kVideo),
              ElementsAre(BufferedRange{.start = Ms(0), .end = Ms(3000)}));
}

TEST_F(MsePlayerTruncationTest,
       AReplacementWithoutAConfigurationStillGetsAnInitialisationSegment) {
  StartFourSeconds();
  ASSERT_TRUE(player_->TruncateTrack(ticket_, kVideo, Ms(2000)).ok());
  runner_->RunPending();
  static_cast<void>(Commands());

  ASSERT_TRUE(Write(kVideo, 2000, 1000).ok());
  EXPECT_THAT(Commands(), ElementsAre("append:1:init", "append:1:media"));
}

TEST_F(MsePlayerTruncationTest, AReplacementOfAnotherTypeChangesTheBufferType) {
  StartFourSeconds();
  ASSERT_TRUE(player_->TruncateTrack(ticket_, kVideo, Ms(2000)).ok());
  runner_->RunPending();
  static_cast<void>(Commands());

  ASSERT_TRUE(
      WriteReplacement(kVideo, 2000, 1000, VideoStream(kVideo, "avc1.4d401e"))
          .ok());
  EXPECT_THAT(Commands(),
              ElementsAre("change_type:video/mp4; codecs=\"avc1.4d401e\"",
                          "append:1:init", "append:1:media"));
}

TEST_F(MsePlayerTruncationTest,
       AppendsInFlightBehindTheCutAreDiscardedAndDoNotHoldTheGrant) {
  options_.max_unsettled_segments = 2;
  StartFourSeconds();
  ASSERT_TRUE(Write(kVideo, 4000, 1000).ok());
  runner_->RunPending();
  ASSERT_TRUE(Write(kVideo, 5000, 1000).ok());
  runner_->RunPending();
  ASSERT_THAT(Events(), ElementsAre("needs:1:30"));
  static_cast<void>(Commands());

  ASSERT_TRUE(player_->TruncateTrack(ticket_, kVideo, Ms(3000)).ok());
  EXPECT_THAT(Commands(), ElementsAre("remove:1:3000-end"));
  runner_->RunPending();
  EXPECT_THAT(Events(), ElementsAre("needs:1:30"));

  source_.Settle();
  EXPECT_THAT(source_.Buffered(kVideo),
              ElementsAre(BufferedRange{.start = Ms(0), .end = Ms(3000)}));
  EXPECT_THAT(Events(), IsEmpty());

  ASSERT_TRUE(WriteReplacement(kVideo, 3000, 1000, VideoStream()).ok());
  source_.Settle();
  EXPECT_THAT(source_.Buffered(kVideo),
              ElementsAre(BufferedRange{.start = Ms(0), .end = Ms(4000)}));
}

TEST_F(MsePlayerTruncationTest, AFailedDiscardedAppendIsStillAnError) {
  StartFourSeconds();
  ASSERT_TRUE(Write(kVideo, 4000, 1000).ok());
  runner_->RunPending();
  static_cast<void>(Events());
  ASSERT_TRUE(player_->TruncateTrack(ticket_, kVideo, Ms(3000)).ok());
  source_.fail_next_append = true;
  source_.Settle(1);
  EXPECT_THAT(Events(), ElementsAre("error:DATA_LOSS:0:1"));
}

TEST_F(MsePlayerTruncationTest, TheSettledEndNeverStaysBeyondTheCut) {
  StartFourSeconds();
  ASSERT_TRUE(player_->TruncateTrack(ticket_, kVideo, Ms(2000)).ok());
  source_.Settle();
  runner_->RunPending();
  static_cast<void>(Events());

  source_.EvictByUserAgent(kVideo, Ms(10000), Ms(11000));
  EXPECT_THAT(Events(), IsEmpty());
}

TEST_F(MsePlayerTruncationTest,
       AnAppendThatStraddlesTheCutKeepsItsHeadAndLosesItsTail) {
  StartFourSeconds();
  ASSERT_TRUE(Write(kVideo, 4000, 2000).ok());
  static_cast<void>(Commands());

  ASSERT_TRUE(player_->TruncateTrack(ticket_, kVideo, Ms(5000)).ok());
  EXPECT_THAT(Commands(), ElementsAre("remove:1:5000-end"));
  source_.Settle();
  EXPECT_THAT(source_.Buffered(kVideo),
              ElementsAre(BufferedRange{.start = Ms(0), .end = Ms(6000)}));
  EXPECT_THAT(Events(), ElementsAre("needs:1:30"));
}

TEST_F(MsePlayerTruncationTest,
       HeldSegmentsAfterTheCutAreDroppedAndThoseAcrossItAreTrimmed) {
  options_.back_buffer_goal = TimeDelta::FromSeconds(30);
  options_.max_unsettled_segments = 3;
  source_.quota_bytes[kVideo] = 2500;
  Create({VideoStream()});
  Fill(kVideo, 0, 2000, 1000);
  Fill(kVideo, 2000, 2000, 1000);
  ASSERT_TRUE(player_->SetPlaybackRate(1.0).ok());
  source_.Notify();
  source_.Play(absl::Seconds(3));
  source_.Notify();
  ASSERT_TRUE(Write(kVideo, 4000, 2000, 1, 1000).ok());
  runner_->RunPending();
  ASSERT_TRUE(Write(kVideo, 6000, 2000, 1, 1000).ok());
  runner_->RunPending();
  source_.Settle();
  static_cast<void>(Events());
  static_cast<void>(Commands());

  ASSERT_TRUE(player_->TruncateTrack(ticket_, kVideo, Ms(5000)).ok());
  EXPECT_THAT(Commands(), ElementsAre("remove:1:5000-end"));
  source_.Settle();
  EXPECT_THAT(Commands(), ElementsAre("append:1:media", "remove:1:5000-end"));
  source_.Settle();
  EXPECT_THAT(source_.Buffered(kVideo),
              ElementsAre(BufferedRange{.start = Ms(2000), .end = Ms(6000)}));
  EXPECT_THAT(Events(), Contains("needs:1:30"));
}

TEST_F(MsePlayerTruncationTest,
       ATrackThatWroteItsEndIsWithdrawnAndEndsAgainLater) {
  Create({VideoStream()});
  Fill(kVideo, 0, 1000);
  Fill(kVideo, 1000, 1000);
  ASSERT_TRUE(player_->EndOfStream(ticket_, kVideo).ok());
  runner_->RunPending();
  ASSERT_THAT(Commands(), Contains("end_of_stream"));
  static_cast<void>(Events());

  ASSERT_TRUE(player_->TruncateTrack(ticket_, kVideo, Ms(1000)).ok());
  EXPECT_THAT(Commands(), ElementsAre("remove:1:1000-end"));
  runner_->RunPending();
  EXPECT_THAT(Events(), ElementsAre("needs:1:30"));
  source_.Settle();
  runner_->RunPending();
  EXPECT_THAT(Commands(), IsEmpty());
  EXPECT_THAT(Events(), IsEmpty());

  ASSERT_TRUE(WriteReplacement(kVideo, 1000, 1000, VideoStream()).ok());
  runner_->RunPending();
  ASSERT_TRUE(player_->EndOfStream(ticket_, kVideo).ok());
  source_.Settle();
  runner_->RunPending();
  EXPECT_THAT(Commands(), Contains("end_of_stream"));
}

TEST_F(MsePlayerTruncationTest,
       NothingIsRemovedFromABufferThatNeverReceivedMedia) {
  Create();
  static_cast<void>(Events());
  static_cast<void>(Commands());

  ASSERT_TRUE(player_->TruncateTrack(ticket_, kVideo, Ms(2000)).ok());
  EXPECT_THAT(Commands(), IsEmpty());
  EXPECT_EQ(Write(kVideo, 0, 1000).code(),
            absl::StatusCode::kFailedPrecondition);
  runner_->RunPending();
  EXPECT_THAT(Events(), ElementsAre("needs:1:30"));
  EXPECT_TRUE(Write(kVideo, 0, 1000).ok());
}

TEST_F(MsePlayerTruncationTest, ReportsNoStateAndLeavesTheElementAlone) {
  StartFourSeconds();
  ASSERT_TRUE(player_->TruncateTrack(ticket_, kAudio, Ms(2000)).ok());
  runner_->RunPending();
  source_.Settle();
  source_.Notify();

  const auto events = Events();
  EXPECT_THAT(events, ElementsAre("needs:2:48"));
  const std::vector<std::string> commands = Commands();
  EXPECT_THAT(commands, ElementsAre("remove:2:2000-end"));
  EXPECT_EQ(Now(), Ms(1000));
}

TEST_F(MsePlayerTruncationTest, AStaleTruncationAfterASeekHasNoEffect) {
  StartFourSeconds();
  const SeekTicket old_ticket = ticket_;
  ++ticket_;
  ASSERT_TRUE(player_->Seek(ticket_, Ms(0)).ok());
  runner_->RunPending();
  static_cast<void>(Commands());
  static_cast<void>(Events());

  EXPECT_TRUE(player_->TruncateTrack(old_ticket, kVideo, Ms(3000)).ok());
  EXPECT_THAT(Commands(), IsEmpty());
  runner_->RunPending();
  EXPECT_THAT(Events(), IsEmpty());
}

TEST_F(MsePlayerTruncationTest, TheGuardFollowsTheOption) {
  options_.truncation_guard = TimeDelta::FromMilliseconds(250);
  StartFourSeconds();
  EXPECT_EQ(player_->TruncateTrack(ticket_, kVideo, Ms(1249)).code(),
            absl::StatusCode::kOutOfRange);
  EXPECT_TRUE(player_->TruncateTrack(ticket_, kVideo, Ms(1250)).ok());
}

}
}
