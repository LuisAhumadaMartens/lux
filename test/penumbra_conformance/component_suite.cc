#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "gtest/gtest.h"
#include "penumbra/interface/components.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/decoder_types.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/interface/task_runner.h"
#include "penumbra_conformance/conformance.h"
#include "penumbra_conformance/port_harness.h"

namespace penumbra::conformance {
namespace {

constexpr size_t kFrameBytes = 2 * sizeof(float);
constexpr size_t kRenderBytes = 64;
constexpr uint8_t kSourceByte = 0x7f;
constexpr uint8_t kPoisonByte = 0xab;

class DecoderEventQueue final : public DecoderCallbacks {
 public:
  absl::Status OnDecoded(DecoderEvent event) override {
    {
      const std::scoped_lock lock(mutex_);
      events_.push_back(std::move(event));
    }
    wake_.notify_one();
    return absl::OkStatus();
  }

  std::optional<DecoderEvent> Next(
      std::chrono::steady_clock::time_point deadline) {
    std::unique_lock lock(mutex_);
    if (!wake_.wait_until(lock, deadline,
                          [this] { return !events_.empty(); })) {
      return std::nullopt;
    }
    auto event = std::move(events_.front());
    events_.pop_front();
    return event;
  }

 private:
  std::mutex mutex_;
  std::condition_variable wake_;
  std::deque<DecoderEvent> events_;
};

std::optional<DecoderCandidate> FirstCandidate(ComponentFactory& factory,
                                               StreamType type) {
  auto candidates = factory.GetDecoderCandidates(type);
  if (!candidates.ok() || candidates->empty()) {
    return std::nullopt;
  }
  return std::move(candidates->front());
}

absl::StatusOr<std::unique_ptr<Decoder>> CreateVideoDecoder(
    ComponentFactory& factory, StreamConfig config, SeekTicket ticket,
    std::shared_ptr<DecoderCallbacks> callbacks) {
  auto candidates = factory.GetDecoderCandidates(StreamType::kVideo);
  if (!candidates.ok()) {
    return candidates.status();
  }
  const auto candidate = std::ranges::find_if(
      *candidates, [&config](const DecoderCandidate& value) {
        return std::ranges::find(value.codecs, config.info.codec) !=
               value.codecs.end();
      });
  if (candidate == candidates->end()) {
    return absl::UnimplementedError("port has no matching video decoder");
  }
  return factory.CreateDecoder(*candidate, std::move(config), ticket,
                               std::move(callbacks));
}

class FixtureDecodeDriver {
 public:
  FixtureDecodeDriver(PortHarness& harness, Decoder& decoder,
                      DecoderEventQueue& receiver,
                      const DecoderVideoFixture& fixture, bool request_hook,
                      std::function<void(ControlTaskRunner::Task)> run)
      : harness_(&harness),
        decoder_(&decoder),
        receiver_(&receiver),
        fixture_(&fixture),
        request_hook_(request_hook),
        run_(std::move(run)) {}

  void Drive() {
    if (request_hook_) {
      run_([this] { status_ = harness_->RequestDecoderData(*decoder_, 1); });
      EXPECT_TRUE(status_.ok()) << status_;
    }
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (status_.ok() && !ended_) {
      if (std::chrono::steady_clock::now() >= deadline) {
        ADD_FAILURE() << "timed out waiting for decoder output";
        break;
      }
      auto event = receiver_->Next(deadline);
      if (!event.has_value()) {
        ADD_FAILURE() << "timed out waiting for decoder output";
        break;
      }
      if (!HandleEvent(*event)) {
        break;
      }
    }
  }

  [[nodiscard]] bool Ended() const { return ended_; }
  std::vector<DecodedVideoFrame> TakeFrames() { return std::move(frames_); }

 private:
  void WriteGrant(size_t maximum) {
    if (next_ == fixture_->samples.size()) {
      status_ = decoder_->EndOfStream(1);
      end_sent_ = status_.ok();
      return;
    }
    const size_t count = std::min(maximum, fixture_->samples.size() - next_);
    status_ = decoder_->WriteSamples(
        1, std::span<const EncodedSample>(fixture_->samples)
               .subspan(next_, count));
    if (status_.ok()) {
      next_ += count;
      if (request_hook_) {
        status_ = harness_->RequestDecoderData(*decoder_, 1);
      }
    }
  }

  bool HandleGrant(const NeedsData& grant) {
    if (grant.track_id != fixture_->config.info.track_id ||
        grant.max_samples == 0 || end_sent_) {
      ADD_FAILURE() << "invalid decoder grant";
      return false;
    }
    run_([this, &grant] { WriteGrant(grant.max_samples); });
    EXPECT_TRUE(status_.ok()) << status_;
    return status_.ok();
  }

  bool HandleEvent(DecoderEvent& event) {
    if (event.ticket != 1) {
      ADD_FAILURE() << "unexpected decoder ticket " << event.ticket;
      return false;
    }
    if (const auto* grant = std::get_if<NeedsData>(&event.detail)) {
      return HandleGrant(*grant);
    }
    if (auto* frame = std::get_if<DecodedVideoFrame>(&event.detail)) {
      frames_.push_back(std::move(*frame));
      return true;
    }
    if (const auto* state = std::get_if<StateChanged>(&event.detail)) {
      EXPECT_EQ(state->state, PlayerState::kEndOfStream);
      EXPECT_EQ(state->track_id, fixture_->config.info.track_id);
      EXPECT_TRUE(end_sent_);
      ended_ = true;
      return true;
    }
    if (const auto* error = std::get_if<PortError>(&event.detail)) {
      ADD_FAILURE() << "decoder error: " << error->status;
    } else {
      ADD_FAILURE() << "unexpected decoder output";
    }
    return false;
  }

  PortHarness* harness_;
  Decoder* decoder_;
  DecoderEventQueue* receiver_;
  const DecoderVideoFixture* fixture_;
  bool request_hook_;
  std::function<void(ControlTaskRunner::Task)> run_;
  absl::Status status_;
  size_t next_ = 0;
  bool end_sent_ = false;
  bool ended_ = false;
  std::vector<DecodedVideoFrame> frames_;
};

std::optional<uint8_t> FirstPixel(
    const std::vector<DecodedVideoFrame>& frames) {
  if (frames.empty() || frames.front().storage == nullptr ||
      frames.front().planes[0].data == nullptr) {
    return std::nullopt;
  }
  return *frames.front().planes[0].data;
}

void CheckFixtureFrames(const DecoderVideoFixture& fixture,
                        const std::vector<DecodedVideoFrame>& frames) {
  ASSERT_EQ(frames.size(), fixture.presentation_times.size());
  for (size_t i = 0; i < frames.size(); ++i) {
    const auto& frame = frames.at(i);
    EXPECT_EQ(frame.presentation_time, fixture.presentation_times.at(i));
    ASSERT_EQ(frame.width, fixture.width);
    ASSERT_EQ(frame.height, fixture.height);
    ASSERT_EQ(frame.format, PixelFormat::kI420);
    ASSERT_NE(frame.storage, nullptr);
    for (size_t plane = 0; plane < frame.planes.size(); ++plane) {
      ASSERT_NE(frame.planes.at(plane).data, nullptr);
      ASSERT_GE(frame.planes.at(plane).stride,
                plane == 0 ? fixture.width : (fixture.width + 1) / 2);
    }
    if (!fixture.frame_digests.empty()) {
      EXPECT_EQ(fixture.digest_frame(frame), fixture.frame_digests.at(i))
          << "frame " << i;
    }
  }
}

class DueFrameSource final : public VideoFrameSource {
 public:
  std::optional<DecodedVideoFrame> TakeDueFrame(
      MediaTime time) noexcept override {
    calls_.fetch_add(1);
    last_micros_.store(time.InMicroseconds());
    if (time < due_) {
      return std::nullopt;
    }
    DecodedVideoFrame frame;
    frame.presentation_time = due_;
    return frame;
  }
  [[nodiscard]] int Calls() const { return calls_.load(); }
  [[nodiscard]] int64_t LastMicros() const { return last_micros_.load(); }
  [[nodiscard]] MediaTime Due() const { return due_; }

 private:
  const MediaTime due_ = MediaTime::FromMilliseconds(10);
  std::atomic<int> calls_{0};
  std::atomic<int64_t> last_micros_{0};
};

class ShortAudioSource final : public AudioSource {
 public:
  size_t Read(std::span<uint8_t> destination) noexcept override {
    reads_.fetch_add(1);
    const size_t bytes = std::min(destination.size(), kFrameBytes);
    std::fill_n(destination.begin(), bytes, kSourceByte);
    return bytes;
  }
  [[nodiscard]] int Reads() const { return reads_.load(); }

 private:
  std::atomic<int> reads_{0};
};

AudioInfo StereoFloat() {
  return AudioInfo{.sample_rate = 48000,
                   .channel_count = 2,
                   .channel_mask = 3,
                   .sample_format = SampleFormat::kF32};
}

}

TEST_P(ComponentConformance, VideoSinkFollowsItsLifecycle) {
  LUX_PORT_REQUIRE(Capability::kComponents);
  Run([this] {
    auto sink = Harness().UnderTest().CreateVideoSink(OutputMode::kTexture);
    ASSERT_TRUE(sink.ok()) << sink.status();
    EXPECT_EQ((*sink)->Start(nullptr).code(),
              absl::StatusCode::kInvalidArgument);
    EXPECT_TRUE((*sink)->Start(std::make_shared<DueFrameSource>()).ok());
    EXPECT_EQ((*sink)->Start(std::make_shared<DueFrameSource>()).code(),
              absl::StatusCode::kFailedPrecondition);
    EXPECT_EQ((*sink)->SetBounds({.width = -1}).code(),
              absl::StatusCode::kInvalidArgument);
    EXPECT_TRUE((*sink)->Stop().ok());
    EXPECT_TRUE((*sink)->Stop().ok());
    EXPECT_EQ((*sink)->Start(std::make_shared<DueFrameSource>()).code(),
              absl::StatusCode::kFailedPrecondition);
  });
}

TEST_P(ComponentConformance, VideoSinkPullsFramesOnlyWhenDue) {
  LUX_PORT_REQUIRE(Capability::kComponents);
  LUX_PORT_REQUIRE(Capability::kVsyncDrive);
  auto source = std::make_shared<DueFrameSource>();
  Run([&] {
    auto sink = Harness().UnderTest().CreateVideoSink(OutputMode::kTexture);
    ASSERT_TRUE(sink.ok()) << sink.status();
    ASSERT_TRUE((*sink)->Start(source).ok());
    const auto early = MediaTime::FromMilliseconds(5);
    EXPECT_FALSE(Harness().DriveVsync(**sink, early).has_value());
    EXPECT_EQ(source->LastMicros(), early.InMicroseconds());
    const auto late = MediaTime::FromMilliseconds(15);
    const auto frame = Harness().DriveVsync(**sink, late);
    ASSERT_TRUE(frame.has_value());
    EXPECT_EQ(frame->presentation_time, source->Due());
    EXPECT_EQ(source->LastMicros(), late.InMicroseconds());
    EXPECT_TRUE((*sink)->Stop().ok());
    const int calls = source->Calls();
    EXPECT_FALSE(Harness().DriveVsync(**sink, late).has_value());
    EXPECT_EQ(source->Calls(), calls);
  });
}

TEST_P(ComponentConformance, AudioSinkFollowsItsLifecycle) {
  LUX_PORT_REQUIRE(Capability::kComponents);
  Run([this] {
    auto sink = Harness().UnderTest().CreateAudioSink();
    ASSERT_TRUE(sink.ok()) << sink.status();
    auto source = std::make_shared<ShortAudioSource>();
    EXPECT_EQ((*sink)->Start(StereoFloat(), nullptr).code(),
              absl::StatusCode::kInvalidArgument);
    auto silent = StereoFloat();
    silent.sample_rate = 0;
    EXPECT_EQ((*sink)->Start(silent, source).code(),
              absl::StatusCode::kInvalidArgument);
    auto mono_less = StereoFloat();
    mono_less.channel_count = 0;
    EXPECT_EQ((*sink)->Start(mono_less, source).code(),
              absl::StatusCode::kInvalidArgument);
    auto unsupported = StereoFloat();
    unsupported.sample_format = SampleFormat::kF32Planar;
    const auto planar = (*sink)->Start(unsupported, source);
    EXPECT_TRUE(planar.code() == absl::StatusCode::kUnimplemented ||
                planar.code() == absl::StatusCode::kInvalidArgument)
        << planar;
    EXPECT_TRUE((*sink)->Start(StereoFloat(), source).ok());
    EXPECT_EQ((*sink)->Start(StereoFloat(), source).code(),
              absl::StatusCode::kFailedPrecondition);
    EXPECT_TRUE((*sink)->Stop().ok());
    EXPECT_TRUE((*sink)->Stop().ok());
  });
}

TEST_P(ComponentConformance, AudioLatencyIsUnknownOrNonNegative) {
  LUX_PORT_REQUIRE(Capability::kComponents);
  Run([this] {
    auto sink = Harness().UnderTest().CreateAudioSink();
    ASSERT_TRUE(sink.ok()) << sink.status();
    ASSERT_TRUE((*sink)
                    ->Start(StereoFloat(), std::make_shared<ShortAudioSource>())
                    .ok());
    const auto latency = (*sink)->GetOutputLatency();
    ASSERT_TRUE(latency.ok()) << latency.status();
    EXPECT_TRUE(latency->is_unknown() || *latency >= TimeDelta::Zero());
    EXPECT_TRUE((*sink)->Stop().ok());
  });
}

TEST_P(ComponentConformance, AudioShortfallIsFilledWithSilenceUntilStop) {
  LUX_PORT_REQUIRE(Capability::kComponents);
  LUX_PORT_REQUIRE(Capability::kAudioRenderDrive);
  auto source = std::make_shared<ShortAudioSource>();
  Run([&] {
    auto sink = Harness().UnderTest().CreateAudioSink();
    ASSERT_TRUE(sink.ok()) << sink.status();
    ASSERT_TRUE((*sink)->Start(StereoFloat(), source).ok());
    std::array<uint8_t, kRenderBytes> buffer{};
    buffer.fill(kPoisonByte);
    const size_t read = Harness().DriveAudioRender(**sink, buffer);
    ASSERT_LE(read, buffer.size());
    EXPECT_EQ(read % kFrameBytes, 0U);
    EXPECT_GT(read, 0U);
    for (size_t i = 0; i < buffer.size(); ++i) {
      EXPECT_EQ(buffer.at(i), i < read ? kSourceByte : 0) << "byte " << i;
    }
    EXPECT_TRUE((*sink)->Stop().ok());
    const int reads = source->Reads();
    buffer.fill(kPoisonByte);
    EXPECT_EQ(Harness().DriveAudioRender(**sink, buffer), 0U);
    EXPECT_EQ(source->Reads(), reads);
    EXPECT_TRUE(
        std::ranges::all_of(buffer, [](uint8_t byte) { return byte == 0; }));
  });
}

TEST_P(ComponentConformance, DecodersRejectInvalidConfiguration) {
  LUX_PORT_REQUIRE(Capability::kComponents);
  Run([this] {
    auto receiver = std::make_shared<RecordingDecoderReceiver>();
    const auto video =
        FirstCandidate(Harness().UnderTest(), StreamType::kVideo);
    const auto audio =
        FirstCandidate(Harness().UnderTest(), StreamType::kAudio);
    ASSERT_TRUE(video.has_value());
    ASSERT_TRUE(audio.has_value());
    EXPECT_EQ(Harness()
                  .UnderTest()
                  .CreateDecoder(*video, AudioStream(), 1, receiver)
                  .status()
                  .code(),
              absl::StatusCode::kInvalidArgument);
    EXPECT_EQ(Harness()
                  .UnderTest()
                  .CreateDecoder(*audio, VideoStream(), 1, receiver)
                  .status()
                  .code(),
              absl::StatusCode::kInvalidArgument);
    EXPECT_EQ(Harness()
                  .UnderTest()
                  .CreateDecoder(*video, VideoStream(), 0, receiver)
                  .status()
                  .code(),
              absl::StatusCode::kInvalidArgument);
    EXPECT_EQ(Harness()
                  .UnderTest()
                  .CreateDecoder(*video, VideoStream(), 1, nullptr)
                  .status()
                  .code(),
              absl::StatusCode::kInvalidArgument);
  });
}

TEST_P(ComponentConformance, DecoderFollowsGrantsAndKeepsOutputAlive) {
  LUX_PORT_REQUIRE(Capability::kComponents);
  LUX_PORT_REQUIRE(Capability::kDataRequestHook);
  auto receiver = std::make_shared<RecordingDecoderReceiver>();
  std::unique_ptr<Decoder> decoder;
  const auto sample = MakeSample(kVideoTrack, 0);
  Run([&] {
    auto result =
        CreateVideoDecoder(Harness().UnderTest(), VideoStream(), 1, receiver);
    ASSERT_TRUE(result.ok()) << result.status();
    decoder = std::move(*result);
    EXPECT_EQ(decoder->WriteSamples(1, {&sample, 1}).code(),
              absl::StatusCode::kFailedPrecondition);
    EXPECT_EQ(decoder->EndOfStream(1).code(),
              absl::StatusCode::kFailedPrecondition);
    EXPECT_TRUE(Harness().RequestDecoderData(*decoder, 1).ok());
  });
  size_t granted = 0;
  ASSERT_TRUE(receiver->ConsumeGrant(1, &granted));
  EXPECT_GT(granted, 0U);
  Run([&] {
    EXPECT_TRUE(decoder->WriteSamples(1, {&sample, 1}).ok());
    EXPECT_EQ(decoder->WriteSamples(1, {&sample, 1}).code(),
              absl::StatusCode::kFailedPrecondition);
  });
  std::shared_ptr<const void> storage;
  for (const auto& event : receiver->Events()) {
    if (const auto* frame = std::get_if<DecodedVideoFrame>(&event.detail)) {
      storage = frame->storage;
    }
  }
  ASSERT_NE(storage, nullptr);
  Run([&] {
    EXPECT_TRUE(decoder->Stop().ok());
    EXPECT_TRUE(decoder->Stop().ok());
    decoder.reset();
  });
  EXPECT_NE(storage, nullptr);
  EXPECT_EQ(receiver->OutsideCallbackScope(), 0U);
}

TEST_P(ComponentConformance, DecoderProducesFixtureVideo) {
  LUX_PORT_REQUIRE(Capability::kComponents);
  LUX_PORT_REQUIRE(Capability::kDecoderVideoFixture);
  auto fixture = Harness().LoadDecoderVideoFixture();
  ASSERT_TRUE(fixture.ok()) << fixture.status();
  ASSERT_FALSE(fixture->samples.empty());
  ASSERT_FALSE(fixture->presentation_times.empty());
  ASSERT_GT(fixture->width, 0);
  ASSERT_GT(fixture->height, 0);
  ASSERT_EQ(static_cast<bool>(fixture->digest_frame),
            !fixture->frame_digests.empty());
  if (!fixture->frame_digests.empty()) {
    ASSERT_EQ(fixture->frame_digests.size(),
              fixture->presentation_times.size());
  }
  auto receiver = std::make_shared<DecoderEventQueue>();
  absl::StatusOr<std::unique_ptr<Decoder>> result =
      absl::UnimplementedError("decoder creation was not attempted");
  Run([&] {
    result =
        CreateVideoDecoder(Harness().UnderTest(), fixture->config, 1, receiver);
  });
  ASSERT_TRUE(result.ok()) << result.status();
  auto decoder = std::move(*result);
  bool ended = false;
  std::vector<DecodedVideoFrame> frames;
  {
    FixtureDecodeDriver driver(
        Harness(), *decoder, *receiver, *fixture,
        Has(Capability::kDataRequestHook),
        [this](ControlTaskRunner::Task task) { Run(std::move(task)); });
    driver.Drive();
    ended = driver.Ended();
    frames = driver.TakeFrames();
  }
  const auto first_pixel = FirstPixel(frames);
  Run([&] {
    EXPECT_TRUE(decoder->Stop().ok());
    decoder.reset();
  });
  ASSERT_TRUE(ended);
  ASSERT_NO_FATAL_FAILURE(CheckFixtureFrames(*fixture, frames));
  ASSERT_TRUE(first_pixel.has_value());
  EXPECT_EQ(*frames.front().planes[0].data, *first_pixel);
}

TEST_P(ComponentConformance, DecoderFlushRequiresAnIncreasingTicket) {
  LUX_PORT_REQUIRE(Capability::kComponents);
  auto receiver = std::make_shared<RecordingDecoderReceiver>();
  Run([&] {
    auto result =
        CreateVideoDecoder(Harness().UnderTest(), VideoStream(), 1, receiver);
    ASSERT_TRUE(result.ok()) << result.status();
    auto decoder = std::move(*result);
    EXPECT_EQ(decoder->Flush(1).code(), absl::StatusCode::kInvalidArgument);
    EXPECT_EQ(decoder->Flush(0).code(), absl::StatusCode::kInvalidArgument);
    EXPECT_TRUE(decoder->Flush(2).ok());
    EXPECT_EQ(decoder->Flush(2).code(), absl::StatusCode::kInvalidArgument);
    EXPECT_TRUE(decoder->Stop().ok());
  });
}

TEST_P(ComponentConformance, DecoderFlushInvalidatesOutstandingGrant) {
  LUX_PORT_REQUIRE(Capability::kComponents);
  LUX_PORT_REQUIRE(Capability::kDataRequestHook);
  auto receiver = std::make_shared<RecordingDecoderReceiver>();
  const auto sample = MakeSample(kVideoTrack, 0);
  absl::StatusOr<std::unique_ptr<Decoder>> result =
      absl::UnimplementedError("video decoder creation was not attempted");
  Run([&] {
    result =
        CreateVideoDecoder(Harness().UnderTest(), VideoStream(), 1, receiver);
  });
  ASSERT_TRUE(result.ok()) << result.status();
  auto decoder = std::move(*result);
  absl::Status initial_request;
  absl::Status flush;
  absl::Status write_without_grant;
  absl::Status fresh_request;
  absl::Status fresh_write;
  Run([&] {
    initial_request = Harness().RequestDecoderData(*decoder, 1);
    if (initial_request.ok()) {
      flush = decoder->Flush(2);
      if (flush.ok()) {
        write_without_grant = decoder->WriteSamples(2, {&sample, 1});
        fresh_request = Harness().RequestDecoderData(*decoder, 1);
        if (fresh_request.ok()) {
          fresh_write = decoder->WriteSamples(2, {&sample, 1});
        }
      }
    }
    EXPECT_TRUE(decoder->Stop().ok());
    decoder.reset();
  });
  ASSERT_TRUE(initial_request.ok()) << initial_request;
  ASSERT_TRUE(flush.ok()) << flush;
  EXPECT_EQ(write_without_grant.code(), absl::StatusCode::kFailedPrecondition);
  ASSERT_TRUE(fresh_request.ok()) << fresh_request;
  EXPECT_TRUE(fresh_write.ok()) << fresh_write;
}

}
