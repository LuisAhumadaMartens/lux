#include "penumbra/web/webcodecs/canvas_video_sink.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <limits>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "fake_frame_output.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "penumbra/interface/components.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/web/webcodecs/frame_output.h"

namespace penumbra::web {
namespace {

using ::testing::ElementsAre;

class ScriptedFrames final : public VideoFrameSource {
 public:
  std::optional<DecodedVideoFrame> TakeDueFrame(
      MediaTime time) noexcept override {
    try {
      requested.push_back(time);
      if (queue.empty() || queue.front().presentation_time > time) {
        return std::nullopt;
      }
      DecodedVideoFrame frame = std::move(queue.front());
      queue.pop_front();
      return frame;
    } catch (...) {
      return std::nullopt;
    }
  }

  void OnFrameRefused(const DecodedVideoFrame& frame) noexcept override {
    try {
      refused.push_back(frame.presentation_time);
    } catch (...) {
      return;
    }
  }

  std::deque<DecodedVideoFrame> queue;
  std::vector<MediaTime> requested;
  std::vector<MediaTime> refused;
};

struct Fixture {
  Fixture()
      : driver(output->CreateCanvasDriver().value()),
        canvas(output->Canvases().back()),
        frames(std::make_shared<ScriptedFrames>()),
        sink(std::make_unique<CanvasVideoSink>(
            driver,
            [this]() -> std::optional<MediaClockReading> { return reading; })) {
  }

  void Queue(int64_t pts_ms, int32_t width = 640, int32_t height = 360) {
    DecodedVideoFrame frame;
    frame.format = PixelFormat::kOpaque;
    frame.presentation_time = MediaTime::FromMilliseconds(pts_ms);
    frame.width = width;
    frame.height = height;
    const uint32_t id = output->AddFrame();
    ids.push_back(id);
    frame.storage = MakeFrameStorage(output, id);
    frames->queue.push_back(std::move(frame));
  }

  void Tick(double interval_ms = 20.0) const {
    ASSERT_NE(canvas->sink, nullptr);
    canvas->sink->OnTick(
        AnimationTick{.timestamp_ms = 0.0, .interval_ms = interval_ms});
  }

  std::shared_ptr<test::FakeFrameOutput> output =
      std::make_shared<test::FakeFrameOutput>();
  std::shared_ptr<CanvasDriver> driver;
  std::shared_ptr<test::FakeCanvasState> canvas;
  std::shared_ptr<ScriptedFrames> frames;
  std::unique_ptr<CanvasVideoSink> sink;
  std::optional<MediaClockReading> reading =
      MediaClockReading{.time = MediaTime::FromSeconds(1), .rate = 1.0};
  std::vector<uint32_t> ids;
};

TEST(CanvasVideoSinkTest, StartStartsTheCanvasDriverWithTheFrameLoop) {
  Fixture fixture;
  EXPECT_FALSE(fixture.canvas->started);
  ASSERT_TRUE(fixture.sink->Start(fixture.frames).ok());
  EXPECT_TRUE(fixture.canvas->started);
  EXPECT_NE(fixture.canvas->sink, nullptr);
}

TEST(CanvasVideoSinkTest, ATickDrawsAtMostOneFrameEvenWhenSeveralAreDue) {
  Fixture fixture;
  fixture.Queue(900);
  fixture.Queue(910);
  fixture.Queue(920);
  ASSERT_TRUE(fixture.sink->Start(fixture.frames).ok());

  fixture.Tick();
  ASSERT_EQ(fixture.canvas->draws.size(), 1U);
  EXPECT_EQ(fixture.canvas->draws[0].frame, fixture.ids[0]);

  fixture.Tick();
  fixture.Tick();
  ASSERT_EQ(fixture.canvas->draws.size(), 3U);
  EXPECT_EQ(fixture.canvas->draws[1].frame, fixture.ids[1]);
  EXPECT_EQ(fixture.canvas->draws[2].frame, fixture.ids[2]);
}

TEST(CanvasVideoSinkTest, ATickNeverDrawsAFrameThatIsNotDue) {
  Fixture fixture;
  fixture.Queue(1100);
  ASSERT_TRUE(fixture.sink->Start(fixture.frames).ok());

  fixture.Tick(20.0);
  EXPECT_TRUE(fixture.canvas->draws.empty());
  EXPECT_THAT(fixture.frames->requested,
              ElementsAre(MediaTime::FromMilliseconds(1020)));

  fixture.reading->time = MediaTime::FromMilliseconds(1079);
  fixture.Tick(20.0);
  EXPECT_TRUE(fixture.canvas->draws.empty());

  fixture.reading->time = MediaTime::FromMilliseconds(1080);
  fixture.Tick(20.0);
  ASSERT_EQ(fixture.canvas->draws.size(), 1U);
  EXPECT_EQ(fixture.canvas->draws[0].frame, fixture.ids[0]);
}

TEST(CanvasVideoSinkTest, TheTargetTimeLeadsByTheIntervalScaledByTheRate) {
  Fixture fixture;
  ASSERT_TRUE(fixture.sink->Start(fixture.frames).ok());

  fixture.reading->rate = 1.0;
  fixture.Tick(20.0);
  fixture.reading->rate = 2.0;
  fixture.Tick(20.0);
  fixture.reading->rate = 0.5;
  fixture.Tick(20.0);
  fixture.reading->rate = 0.0;
  fixture.Tick(20.0);

  EXPECT_THAT(fixture.frames->requested,
              ElementsAre(MediaTime::FromMilliseconds(1020),
                          MediaTime::FromMilliseconds(1040),
                          MediaTime::FromMilliseconds(1010),
                          MediaTime::FromMilliseconds(1000)));
}

TEST(CanvasVideoSinkTest, ATickWithoutAClockReadingAsksForNoFrame) {
  Fixture fixture;
  fixture.Queue(0);
  ASSERT_TRUE(fixture.sink->Start(fixture.frames).ok());

  fixture.reading.reset();
  fixture.Tick();
  fixture.reading =
      MediaClockReading{.time = MediaTime::Unknown(), .rate = 1.0};
  fixture.Tick();

  EXPECT_TRUE(fixture.frames->requested.empty());
  EXPECT_TRUE(fixture.canvas->draws.empty());
}

TEST(CanvasVideoSinkTest, ALostContextRefusesFramesAndKeepsTheTicksRunning) {
  Fixture fixture;
  fixture.Queue(900);
  fixture.Queue(910);
  fixture.Queue(920);
  ASSERT_TRUE(fixture.sink->Start(fixture.frames).ok());

  fixture.Tick();
  ASSERT_EQ(fixture.canvas->draws.size(), 1U);

  fixture.canvas->context_lost = true;
  fixture.Tick();
  fixture.Tick();
  fixture.Tick();
  EXPECT_EQ(fixture.frames->requested.size(), 4U);
  EXPECT_THAT(fixture.frames->refused,
              ElementsAre(MediaTime::FromMilliseconds(910),
                          MediaTime::FromMilliseconds(920)));
  EXPECT_EQ(fixture.canvas->draws.size(), 1U);
  EXPECT_EQ(fixture.sink->PlaybackQuality().presented_frames, 1U);
  EXPECT_EQ(fixture.sink->PlaybackQuality().dropped_frames, 2U);
  EXPECT_FALSE(fixture.canvas->stopped);
}

TEST(CanvasVideoSinkTest, ARestoreRedrawsTheNewestFrameTheViewerShouldSee) {
  Fixture fixture;
  fixture.Queue(900);
  fixture.Queue(910);
  ASSERT_TRUE(fixture.sink->Start(fixture.frames).ok());

  fixture.Tick();
  fixture.canvas->context_lost = true;
  fixture.Tick();
  fixture.canvas->context_lost = false;
  fixture.canvas->sink->OnContextRestored();

  ASSERT_EQ(fixture.canvas->draws.size(), 2U);
  EXPECT_EQ(fixture.canvas->draws[1].frame, fixture.ids[1]);
  EXPECT_EQ(fixture.sink->PlaybackQuality().presented_frames, 1U);
}

TEST(CanvasVideoSinkTest, ARestoreWithNothingOnScreenDrawsNothing) {
  Fixture fixture;
  ASSERT_TRUE(fixture.sink->Start(fixture.frames).ok());
  fixture.canvas->sink->OnContextRestored();
  EXPECT_TRUE(fixture.canvas->draws.empty());
}

TEST(CanvasVideoSinkTest, ARestoreThatStillFailsDoesNotCountADroppedFrame) {
  Fixture fixture;
  fixture.Queue(900);
  ASSERT_TRUE(fixture.sink->Start(fixture.frames).ok());
  fixture.Tick();

  fixture.canvas->context_lost = true;
  fixture.canvas->sink->OnContextRestored();
  EXPECT_EQ(fixture.sink->PlaybackQuality().dropped_frames, 0U);

  fixture.canvas->context_lost = false;
  fixture.canvas->sink->OnContextRestored();
  EXPECT_EQ(fixture.canvas->draws.size(), 2U);
}

TEST(CanvasVideoSinkTest, HoldsAtMostOneFrameAfterADraw) {
  Fixture fixture;
  for (int64_t pts = 900; pts <= 940; pts += 10) {
    fixture.Queue(pts);
  }
  ASSERT_TRUE(fixture.sink->Start(fixture.frames).ok());
  EXPECT_EQ(fixture.output->OpenFrames(), 5U);

  for (size_t tick = 0; tick < 5; ++tick) {
    fixture.Tick();
    EXPECT_EQ(fixture.output->OpenFrames(), 5U - tick);
    EXPECT_LE(fixture.output->OpenFrames() - fixture.frames->queue.size(), 1U);
  }
  EXPECT_EQ(fixture.output->OpenFrames(), 1U);
  EXPECT_EQ(fixture.output->CloseCount(fixture.ids[0]), 1U);
  EXPECT_EQ(fixture.output->CloseCount(fixture.ids[4]), 0U);
}

TEST(CanvasVideoSinkTest, StopClearsTheCanvasAndReleasesTheFrameOnScreen) {
  Fixture fixture;
  fixture.Queue(900);
  ASSERT_TRUE(fixture.sink->Start(fixture.frames).ok());
  fixture.Tick();
  EXPECT_TRUE(fixture.sink->HoldsFrame());
  EXPECT_EQ(fixture.output->OpenFrames(), 1U);

  ASSERT_TRUE(fixture.sink->Stop().ok());
  EXPECT_EQ(fixture.canvas->clears, 1U);
  EXPECT_TRUE(fixture.canvas->stopped);
  EXPECT_EQ(fixture.canvas->sink, nullptr);
  EXPECT_FALSE(fixture.sink->HoldsFrame());
  EXPECT_EQ(fixture.output->OpenFrames(), 0U);
  EXPECT_TRUE(fixture.sink->Stop().ok());
  EXPECT_EQ(fixture.canvas->clears, 1U);
}

TEST(CanvasVideoSinkTest, StopWithNothingDrawnLeavesTheCanvasAlone) {
  Fixture fixture;
  ASSERT_TRUE(fixture.sink->Start(fixture.frames).ok());
  ASSERT_TRUE(fixture.sink->Stop().ok());
  EXPECT_EQ(fixture.canvas->clears, 0U);
  EXPECT_TRUE(fixture.canvas->stopped);
}

TEST(CanvasVideoSinkTest, DestroyingTheSinkStopsTheDriver) {
  Fixture fixture;
  ASSERT_TRUE(fixture.sink->Start(fixture.frames).ok());
  fixture.sink.reset();
  EXPECT_TRUE(fixture.canvas->stopped);
  EXPECT_EQ(fixture.canvas->sink, nullptr);
}

TEST(CanvasVideoSinkTest, ATickAfterStopReachesNoFrameSource) {
  Fixture fixture;
  ASSERT_TRUE(fixture.sink->Start(fixture.frames).ok());
  const std::shared_ptr<CanvasDriverSink> loop = fixture.canvas->sink;
  ASSERT_NE(loop, nullptr);
  ASSERT_TRUE(fixture.sink->Stop().ok());

  loop->OnTick(AnimationTick{.timestamp_ms = 0.0, .interval_ms = 16.0});
  loop->OnContextRestored();
  EXPECT_TRUE(fixture.frames->requested.empty());
  EXPECT_TRUE(fixture.canvas->draws.empty());
}

TEST(CanvasVideoSinkTest, StartRejectsMisuse) {
  Fixture fixture;
  EXPECT_EQ(fixture.sink->Start(nullptr).code(),
            absl::StatusCode::kInvalidArgument);
  ASSERT_TRUE(fixture.sink->Start(fixture.frames).ok());
  EXPECT_EQ(fixture.sink->Start(fixture.frames).code(),
            absl::StatusCode::kFailedPrecondition);
  ASSERT_TRUE(fixture.sink->Stop().ok());
  EXPECT_EQ(fixture.sink->Start(fixture.frames).code(),
            absl::StatusCode::kFailedPrecondition);
}

TEST(CanvasVideoSinkTest, AFailedDriverStartLeavesTheActiveSinkRunning) {
  Fixture fixture;
  ASSERT_TRUE(fixture.sink->Start(fixture.frames).ok());

  {
    CanvasVideoSink second(fixture.driver, nullptr);
    EXPECT_EQ(second.Start(fixture.frames).code(),
              absl::StatusCode::kFailedPrecondition);
    EXPECT_EQ(second.RunFrame(MediaTime::Zero()).code(),
              absl::StatusCode::kFailedPrecondition);
  }

  EXPECT_FALSE(fixture.canvas->stopped);
  fixture.Tick();
  EXPECT_EQ(fixture.frames->requested.size(), 1U);
}

TEST(CanvasVideoSinkTest, RunFrameBeforeStartIsRefused) {
  Fixture fixture;
  EXPECT_EQ(fixture.sink->RunFrame(MediaTime::Zero()).code(),
            absl::StatusCode::kFailedPrecondition);
}

TEST(CanvasVideoSinkTest, BoundsAreValidatedAndOtherwiseIgnored) {
  Fixture fixture;
  EXPECT_TRUE(
      fixture.sink
          ->SetBounds(OutputBounds{
              .x = 0, .y = 0, .width = 1280, .height = 720, .z_order = 0})
          .ok());
  EXPECT_EQ(fixture.sink
                ->SetBounds(OutputBounds{
                    .x = 0, .y = 0, .width = -1, .height = 720, .z_order = 0})
                .code(),
            absl::StatusCode::kInvalidArgument);
}

TEST(CanvasVideoSinkTest, TheDisplaySizeFollowsTheSampleAspectRatio) {
  Fixture fixture;
  fixture.Queue(900, 720, 576);
  fixture.Queue(910, 720, 576);
  ASSERT_TRUE(fixture.sink->Start(fixture.frames).ok());

  fixture.Tick();
  VideoInfo info;
  info.sample_aspect_ratio = Rational::Of(16, 15);
  fixture.sink->SetVideoInfo(info);
  fixture.Tick();

  ASSERT_EQ(fixture.canvas->draws.size(), 2U);
  EXPECT_EQ(fixture.canvas->draws[0].display_width, 720);
  EXPECT_EQ(fixture.canvas->draws[0].display_height, 576);
  EXPECT_EQ(fixture.canvas->draws[1].display_width, 768);
  EXPECT_EQ(fixture.canvas->draws[1].display_height, 576);
}

TEST(CanvasVideoSinkTest, ARestoreRedrawsWithTheCurrentAspectRatio) {
  Fixture fixture;
  fixture.Queue(900, 720, 576);
  ASSERT_TRUE(fixture.sink->Start(fixture.frames).ok());
  VideoInfo info;
  info.sample_aspect_ratio = Rational::Of(4, 3);
  fixture.sink->SetVideoInfo(info);
  fixture.Tick();
  fixture.canvas->sink->OnContextRestored();

  ASSERT_EQ(fixture.canvas->draws.size(), 2U);
  EXPECT_EQ(fixture.canvas->draws[1].display_width, 960);
}

TEST(MakeDrawRequestTest, FallsBackToTheFrameSizeWhenTheRatioIsUnusable) {
  EXPECT_EQ(MakeDrawRequest(3, 640, 360, Rational()).display_width, 640);
  EXPECT_EQ(MakeDrawRequest(3, 0, 360, Rational::Of(2, 1)).display_width, 0);
  EXPECT_EQ(MakeDrawRequest(3, 640, 0, Rational::Of(2, 1)).display_height, 0);
  const std::optional<Rational> huge = Rational::Create(int64_t{1} << 40, 3);
  ASSERT_TRUE(huge.has_value());
  EXPECT_EQ(MakeDrawRequest(3, 640, 360, *huge).display_width, 640);
}

TEST(MakeDrawRequestTest, RoundsToTheNearestPixelAndNeverReachesZero) {
  EXPECT_EQ(MakeDrawRequest(1, 3, 2, Rational::Of(1, 2)).display_width, 2);
  EXPECT_EQ(MakeDrawRequest(1, 1, 2, Rational::Of(1, 4)).display_width, 1);
  EXPECT_EQ(MakeDrawRequest(1, 1, 2, Rational::Of(1, 4)).frame, 1U);
}

TEST(CanvasVideoSinkTest, AFrameThatTheOutputDoesNotNameIsRefused) {
  Fixture fixture;
  DecodedVideoFrame planar;
  planar.format = PixelFormat::kI420;
  planar.presentation_time = MediaTime::FromMilliseconds(900);
  planar.width = 640;
  planar.height = 360;
  fixture.frames->queue.push_back(planar);
  ASSERT_TRUE(fixture.sink->Start(fixture.frames).ok());

  fixture.Tick();
  EXPECT_TRUE(fixture.canvas->draws.empty());
  EXPECT_THAT(fixture.frames->refused,
              ElementsAre(MediaTime::FromMilliseconds(900)));
  EXPECT_EQ(fixture.sink->PlaybackQuality().dropped_frames, 1U);
  EXPECT_FALSE(fixture.sink->HoldsFrame());
}

TEST(CanvasVideoSinkTest, AnUndrawableFrameKeepsTheFrameAlreadyOnScreen) {
  Fixture fixture;
  fixture.Queue(900);
  DecodedVideoFrame planar;
  planar.format = PixelFormat::kI420;
  planar.presentation_time = MediaTime::FromMilliseconds(910);
  fixture.frames->queue.push_back(planar);
  ASSERT_TRUE(fixture.sink->Start(fixture.frames).ok());

  fixture.Tick();
  fixture.Tick();
  fixture.canvas->sink->OnContextRestored();
  ASSERT_EQ(fixture.canvas->draws.size(), 2U);
  EXPECT_EQ(fixture.canvas->draws[1].frame, fixture.ids[0]);
}

TEST(CanvasVideoSinkTest, CountsPresentedFrames) {
  Fixture fixture;
  fixture.Queue(900);
  fixture.Queue(910);
  ASSERT_TRUE(fixture.sink->Start(fixture.frames).ok());
  fixture.Tick();
  fixture.Tick();
  fixture.Tick();
  EXPECT_EQ(fixture.sink->PlaybackQuality().presented_frames, 2U);
  EXPECT_EQ(fixture.sink->PlaybackQuality().dropped_frames, 0U);
}

TEST(FrameLookaheadTest, ScalesTheIntervalByTheRate) {
  EXPECT_EQ(FrameLookahead(16.667, 1.0), TimeDelta::FromMicroseconds(16667));
  EXPECT_EQ(FrameLookahead(20.0, 2.0), TimeDelta::FromMicroseconds(40000));
  EXPECT_EQ(FrameLookahead(20.0, 0.25), TimeDelta::FromMicroseconds(5000));
}

TEST(FrameLookaheadTest, IsZeroWhenThereIsNothingToLookAheadTo) {
  const double nan = std::numeric_limits<double>::quiet_NaN();
  const double inf = std::numeric_limits<double>::infinity();
  EXPECT_EQ(FrameLookahead(0.0, 1.0), TimeDelta::Zero());
  EXPECT_EQ(FrameLookahead(-5.0, 1.0), TimeDelta::Zero());
  EXPECT_EQ(FrameLookahead(20.0, 0.0), TimeDelta::Zero());
  EXPECT_EQ(FrameLookahead(20.0, -1.0), TimeDelta::Zero());
  EXPECT_EQ(FrameLookahead(nan, 1.0), TimeDelta::Zero());
  EXPECT_EQ(FrameLookahead(20.0, nan), TimeDelta::Zero());
  EXPECT_EQ(FrameLookahead(inf, 1.0), TimeDelta::Zero());
  EXPECT_EQ(FrameLookahead(20.0, inf), TimeDelta::Zero());
}

TEST(FrameLookaheadTest, NeverLooksFurtherThanAQuarterOfASecond) {
  EXPECT_EQ(FrameLookahead(1000.0, 1.0), TimeDelta::FromMilliseconds(250));
  EXPECT_EQ(FrameLookahead(100.0, 16.0), TimeDelta::FromMilliseconds(250));
  EXPECT_EQ(FrameLookahead(1.0e307, 1.0e-308),
            TimeDelta::FromMicroseconds(100));
}

}
}
