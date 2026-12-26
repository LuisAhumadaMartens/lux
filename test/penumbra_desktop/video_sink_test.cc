#include "penumbra/desktop/video/video_sink.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include "absl/status/status.h"
#include "gtest/gtest.h"
#include "penumbra/desktop/desktop_port.h"
#include "penumbra/desktop/video/video_geometry.h"
#include "penumbra/interface/components.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/stream_info.h"
#include "recording_presenter.h"

namespace penumbra::desktop::test {
namespace {

class DueAtTenMilliseconds final : public VideoFrameSource {
 public:
  std::optional<DecodedVideoFrame> TakeDueFrame(
      MediaTime time) noexcept override {
    calls_.fetch_add(1);
    if (time < MediaTime::FromMilliseconds(10)) {
      return std::nullopt;
    }
    if (protect_at_take_) {
      protected_.store(true);
    }
    DecodedVideoFrame frame;
    frame.presentation_time = MediaTime::FromMilliseconds(10);
    frame.format = format_;
    return frame;
  }

  void OnFrameRefused(const DecodedVideoFrame& frame) noexcept override {
    refused_.fetch_add(1);
    last_refused_ = frame.presentation_time;
  }

  void ReturnFramesWithoutSurfaces() { format_ = PixelFormat::kOpaque; }

  void HoldProtectedFrames() { protected_.store(true); }

  void HoldProtectedFramesFromTheNextTake() { protect_at_take_ = true; }

  [[nodiscard]] bool HoldsProtectedFrames() const noexcept override {
    return protected_.load();
  }

  [[nodiscard]] int Calls() const { return calls_.load(); }
  [[nodiscard]] int Refused() const { return refused_.load(); }
  [[nodiscard]] MediaTime LastRefused() const { return last_refused_; }

 private:
  std::atomic<int> calls_{0};
  std::atomic<int> refused_{0};
  std::atomic<bool> protected_{false};
  bool protect_at_take_ = false;
  PixelFormat format_ = PixelFormat::kI420;
  MediaTime last_refused_ = MediaTime::Unknown();
};

struct Fixture {
  std::shared_ptr<RecordingPresenter> presenter =
      std::make_shared<RecordingPresenter>();
  DesktopVideoSink sink{presenter};
  std::shared_ptr<DueAtTenMilliseconds> source =
      std::make_shared<DueAtTenMilliseconds>();
};

TEST(DesktopVideoSinkContract, DefaultHeadlessSinkFollowsItsLifecycle) {
  DesktopPortOptions options;
  options.headless = true;
  auto port = CreatePort(options);
  ASSERT_TRUE(port.ok()) << port.status();
  auto sink = (*port)->CreateVideoSink(OutputMode::kTexture);
  ASSERT_TRUE(sink.ok()) << sink.status();
  auto source = std::make_shared<DueAtTenMilliseconds>();
  EXPECT_EQ((*sink)->Start(nullptr).code(), absl::StatusCode::kInvalidArgument);
  ASSERT_TRUE((*sink)->Start(source).ok());
  EXPECT_EQ((*sink)->Start(source).code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(
      (*sink)
          ->SetBounds({.x = 0, .y = 0, .width = -1, .height = 0, .z_order = 0})
          .code(),
      absl::StatusCode::kInvalidArgument);
  EXPECT_TRUE((*sink)->Stop().ok());
  EXPECT_TRUE((*sink)->Stop().ok());
  EXPECT_EQ((*sink)->Start(source).code(),
            absl::StatusCode::kFailedPrecondition);
}

TEST(DesktopVideoSinkContract, TheStreamFrameRateReachesThePresenter) {
  Fixture fixture;
  VideoInfo info;
  info.frame_rate = Rational::Of(24000, 1001);
  fixture.sink.SetVideoInfo(info);
  EXPECT_EQ(fixture.presenter->ContentFrameRate(), Rational::Of(24000, 1001));
  info.frame_rate = Rational::Of(50, 1);
  fixture.sink.SetVideoInfo(info);
  EXPECT_EQ(fixture.presenter->ContentFrameRate(), Rational::Of(50, 1));
}

TEST(DesktopVideoSinkContract, TheStreamHdrMetadataReachesThePresenter) {
  Fixture fixture;
  ASSERT_TRUE(fixture.sink.Start(fixture.source).ok());
  VideoInfo info;
  info.hdr_static_metadata.max_content_light_level = 4000;
  MasteringDisplayMetadata mastering;
  mastering.max_luminance = 10000000;
  mastering.min_luminance = 50;
  info.hdr_static_metadata.mastering_display = mastering;
  fixture.sink.SetVideoInfo(info);
  ASSERT_TRUE(fixture.sink.RunFrame(MediaTime::FromMilliseconds(10)).ok());
  EXPECT_EQ(fixture.presenter->LastHdrStaticMetadata(),
            info.hdr_static_metadata);
  fixture.sink.SetVideoInfo(VideoInfo{});
  ASSERT_TRUE(fixture.sink.RunFrame(MediaTime::FromMilliseconds(20)).ok());
  EXPECT_EQ(fixture.presenter->LastHdrStaticMetadata(), HdrStaticMetadata{});
}

TEST(DesktopVideoSinkContract, HdrDisplaySettingsReachEveryPresentRequest) {
  Fixture fixture;
  ASSERT_TRUE(fixture.sink.Start(fixture.source).ok());
  ASSERT_TRUE(fixture.sink.RunFrame(MediaTime::FromMilliseconds(10)).ok());
  EXPECT_EQ(fixture.presenter->LastHdrOutput(), HdrOutputMode::kAuto);
  EXPECT_EQ(fixture.presenter->LastToneMapping(),
            ToneMappingAlgorithm::kBt2390);
  fixture.sink.SetDisplaySettings(
      {.hdr_output = HdrOutputMode::kSdr,
       .tone_mapping = ToneMappingAlgorithm::kClip});
  ASSERT_TRUE(fixture.sink.RunFrame(MediaTime::FromMilliseconds(20)).ok());
  EXPECT_EQ(fixture.presenter->LastHdrOutput(), HdrOutputMode::kSdr);
  EXPECT_EQ(fixture.presenter->LastToneMapping(), ToneMappingAlgorithm::kClip);
}

TEST(DesktopVideoSinkContract, FitReachesEveryPresentRequestAtOnce) {
  Fixture fixture;
  ASSERT_TRUE(fixture.sink.Start(fixture.source).ok());
  ASSERT_TRUE(fixture.sink.RunFrame(MediaTime::FromMilliseconds(10)).ok());
  EXPECT_EQ(fixture.presenter->LastFit(), VideoFit::kContain);
  fixture.sink.SetDisplaySettings({.fit = VideoFit::kCover});
  ASSERT_TRUE(fixture.sink.RunFrame(MediaTime::FromMilliseconds(20)).ok());
  EXPECT_EQ(fixture.presenter->LastFit(), VideoFit::kCover);
  fixture.sink.SetDisplaySettings({.fit = VideoFit::kStretch});
  ASSERT_TRUE(fixture.sink.RunFrame(MediaTime::FromMilliseconds(30)).ok());
  EXPECT_EQ(fixture.presenter->LastFit(), VideoFit::kStretch);
}

TEST(DesktopVideoSinkContract, FillReachesEveryPresentRequestAtOnce) {
  Fixture fixture;
  ASSERT_TRUE(fixture.sink.Start(fixture.source).ok());
  ASSERT_TRUE(fixture.sink.RunFrame(MediaTime::FromMilliseconds(10)).ok());
  EXPECT_EQ(fixture.presenter->LastFill(), VideoFill{});
  const VideoFill teal{
      .mode = VideoFillMode::kSolid,
      .colour = {.red = 0, .green = 128, .blue = 128, .alpha = 255}};
  fixture.sink.SetDisplaySettings({.fill = teal});
  ASSERT_TRUE(fixture.sink.RunFrame(MediaTime::FromMilliseconds(20)).ok());
  EXPECT_EQ(fixture.presenter->LastFill(), teal);
}

TEST(DesktopVideoSinkContract, EachSinkPresentsAsItsOwnSource) {
  Fixture first;
  Fixture second;
  ASSERT_TRUE(first.sink.Start(first.source).ok());
  ASSERT_TRUE(second.sink.Start(second.source).ok());
  ASSERT_TRUE(first.sink.RunFrame(MediaTime::FromMilliseconds(10)).ok());
  const uint64_t source = first.presenter->LastSource();
  ASSERT_TRUE(first.sink.RunFrame(MediaTime::FromMilliseconds(20)).ok());
  ASSERT_TRUE(second.sink.RunFrame(MediaTime::FromMilliseconds(10)).ok());
  EXPECT_NE(source, 0U);
  EXPECT_EQ(first.presenter->LastSource(), source);
  EXPECT_NE(second.presenter->LastSource(), source);
}

TEST(DesktopVideoSinkContract, AProtectedPictureMarksEveryLaterRequest) {
  Fixture fixture;
  ASSERT_TRUE(fixture.sink.Start(fixture.source).ok());
  ASSERT_TRUE(fixture.sink.RunFrame(MediaTime::FromMilliseconds(5)).ok());
  EXPECT_FALSE(fixture.presenter->LastProtectedContent());
  ASSERT_TRUE(
      fixture.sink.RunFrame(MediaTime::FromMilliseconds(10), true).ok());
  EXPECT_TRUE(fixture.presenter->LastProtectedContent());
  ASSERT_TRUE(
      fixture.sink.RunFrame(MediaTime::FromMilliseconds(20), false).ok());
  EXPECT_TRUE(fixture.presenter->LastProtectedContent());
  ASSERT_TRUE(fixture.sink.RunFrame(MediaTime::FromMilliseconds(30)).ok());
  EXPECT_TRUE(fixture.presenter->LastProtectedContent());
}

TEST(DesktopVideoSinkContract, TheMarkIsKeptFromBeforeTheSinkCanPresent) {
  Fixture fixture;
  EXPECT_EQ(fixture.sink.RunFrame(MediaTime::Zero(), true).code(),
            absl::StatusCode::kFailedPrecondition);
  ASSERT_TRUE(fixture.sink.Start(fixture.source).ok());
  ASSERT_TRUE(
      fixture.sink.RunFrame(MediaTime::FromMilliseconds(10), false).ok());
  EXPECT_TRUE(fixture.presenter->LastProtectedContent());
}

TEST(DesktopVideoSinkContract, QueuedProtectedFramesMarkTheRequestThemselves) {
  Fixture fixture;
  ASSERT_TRUE(fixture.sink.Start(fixture.source).ok());
  ASSERT_TRUE(
      fixture.sink.RunFrame(MediaTime::FromMilliseconds(5), false).ok());
  EXPECT_FALSE(fixture.presenter->LastProtectedContent());
  fixture.source->HoldProtectedFrames();
  ASSERT_TRUE(
      fixture.sink.RunFrame(MediaTime::FromMilliseconds(5), false).ok());
  EXPECT_TRUE(fixture.presenter->LastProtectedContent());
  ASSERT_TRUE(
      fixture.sink.RunFrame(MediaTime::FromMilliseconds(10), false).ok());
  EXPECT_TRUE(fixture.presenter->LastProtectedContent());
}

TEST(DesktopVideoSinkContract, AMarkSetWhileTheFrameIsTakenMarksThatFrame) {
  Fixture fixture;
  ASSERT_TRUE(fixture.sink.Start(fixture.source).ok());
  ASSERT_TRUE(
      fixture.sink.RunFrame(MediaTime::FromMilliseconds(5), false).ok());
  EXPECT_FALSE(fixture.presenter->LastProtectedContent());
  fixture.source->HoldProtectedFramesFromTheNextTake();
  ASSERT_TRUE(
      fixture.sink.RunFrame(MediaTime::FromMilliseconds(10), false).ok());
  EXPECT_EQ(fixture.presenter->Stats().presented_frames, 1U);
  EXPECT_TRUE(fixture.presenter->LastProtectedContent());
}

TEST(DesktopVideoSinkContract, TheNextSinkStartsWithoutTheMark) {
  Fixture first;
  Fixture second;
  ASSERT_TRUE(first.sink.Start(first.source).ok());
  ASSERT_TRUE(second.sink.Start(second.source).ok());
  ASSERT_TRUE(first.sink.RunFrame(MediaTime::FromMilliseconds(10), true).ok());
  ASSERT_TRUE(second.sink.RunFrame(MediaTime::FromMilliseconds(10)).ok());
  EXPECT_TRUE(first.presenter->LastProtectedContent());
  EXPECT_FALSE(second.presenter->LastProtectedContent());
}

TEST(DesktopVideoSinkContract, FrameSamplingIsWhatThePresenterDeclares) {
  const Fixture fixture;
  EXPECT_EQ(fixture.sink.GetFrameSampling(), FrameSampling::kEveryFrame);
  fixture.presenter->SetFrameSampling(FrameSampling::kThrottled);
  EXPECT_EQ(fixture.sink.GetFrameSampling(), FrameSampling::kThrottled);
  fixture.presenter->SetFrameSampling(FrameSampling::kNone);
  EXPECT_EQ(fixture.sink.GetFrameSampling(), FrameSampling::kNone);
}

TEST(DesktopVideoSinkContract, DisplaySettingsReachThePresenterUntilItStops) {
  Fixture fixture;
  VideoSink& sink = fixture.sink;
  sink.SetDisplaySettings({.rate_match = DisplayRateMatch::kOff});
  sink.SetDisplaySettings({.rate_match = DisplayRateMatch::kAlways});
  EXPECT_EQ(fixture.presenter->RateMatchModes(),
            (std::vector<DisplayRateMatch>{DisplayRateMatch::kOff,
                                           DisplayRateMatch::kAlways}));
  EXPECT_TRUE(sink.Stop().ok());
  sink.SetDisplaySettings({.rate_match = DisplayRateMatch::kSeamless});
  sink.SetVideoInfo(VideoInfo{});
  EXPECT_EQ(fixture.presenter->RateMatchModes().size(), 2U);
}

TEST(DesktopVideoSinkContract, StartRejectsNullAndSecondStart) {
  Fixture fixture;
  EXPECT_EQ(fixture.sink.Start(nullptr).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_TRUE(fixture.sink.Start(fixture.source).ok());
  EXPECT_EQ(fixture.sink.Start(fixture.source).code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(fixture.sink.Start(std::make_shared<DueAtTenMilliseconds>()).code(),
            absl::StatusCode::kFailedPrecondition);
}

TEST(DesktopVideoSinkContract, StartAfterStopIsAPreconditionFailure) {
  Fixture fixture;
  ASSERT_TRUE(fixture.sink.Start(fixture.source).ok());
  EXPECT_TRUE(fixture.sink.Stop().ok());
  EXPECT_TRUE(fixture.sink.Stop().ok());
  EXPECT_EQ(fixture.sink.Start(fixture.source).code(),
            absl::StatusCode::kFailedPrecondition);
}

TEST(DesktopVideoSinkContract, NegativeBoundsAreRejectedAndKeepTheOldBounds) {
  Fixture fixture;
  ASSERT_TRUE(fixture.sink.Start(fixture.source).ok());
  ASSERT_TRUE(fixture.sink
                  .SetBounds(OutputBounds{
                      .x = 1, .y = 2, .width = 30, .height = 40, .z_order = 0})
                  .ok());
  EXPECT_EQ(fixture.sink
                .SetBounds(OutputBounds{
                    .x = 0, .y = 0, .width = -1, .height = 10, .z_order = 0})
                .code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(fixture.sink
                .SetBounds(OutputBounds{
                    .x = 0, .y = 0, .width = 10, .height = -1, .z_order = 0})
                .code(),
            absl::StatusCode::kInvalidArgument);
  ASSERT_TRUE(fixture.sink.RunFrame(MediaTime::FromMilliseconds(10)).ok());
  EXPECT_EQ(fixture.presenter->Bounds(),
            (PixelRect{.x = 1, .y = 2, .width = 30, .height = 40}));
}

TEST(DesktopVideoSinkContract, ZeroExtentClearsTheBounds) {
  Fixture fixture;
  ASSERT_TRUE(fixture.sink.Start(fixture.source).ok());
  ASSERT_TRUE(fixture.sink
                  .SetBounds(OutputBounds{
                      .x = 1, .y = 2, .width = 30, .height = 40, .z_order = 0})
                  .ok());
  ASSERT_TRUE(fixture.sink.SetBounds(OutputBounds{}).ok());
  ASSERT_TRUE(fixture.sink.RunFrame(MediaTime::FromMilliseconds(10)).ok());
  EXPECT_FALSE(fixture.presenter->Bounds().has_value());
}

TEST(DesktopVideoSinkContract, FramesArePulledAndPresentedOnlyWhenDue) {
  Fixture fixture;
  EXPECT_EQ(fixture.sink.RunFrame(MediaTime::Zero()).code(),
            absl::StatusCode::kFailedPrecondition);
  ASSERT_TRUE(fixture.sink.Start(fixture.source).ok());
  ASSERT_TRUE(fixture.sink.RunFrame(MediaTime::FromMilliseconds(5)).ok());
  EXPECT_FALSE(fixture.presenter->TakeLastFrame().has_value());
  EXPECT_EQ(fixture.sink.PlaybackQuality().presented_frames, 0U);
  ASSERT_TRUE(fixture.sink.RunFrame(MediaTime::FromMilliseconds(15)).ok());
  const std::optional<DecodedVideoFrame> frame =
      fixture.presenter->TakeLastFrame();
  ASSERT_TRUE(frame.has_value());
  EXPECT_EQ(frame->presentation_time, MediaTime::FromMilliseconds(10));
  EXPECT_EQ(fixture.sink.PlaybackQuality().presented_frames, 1U);
  EXPECT_EQ(fixture.source->Calls(), 2);
  EXPECT_TRUE(fixture.sink.Stop().ok());
  EXPECT_EQ(fixture.sink.RunFrame(MediaTime::FromMilliseconds(15)).code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(fixture.source->Calls(), 2);
}

TEST(DesktopVideoSinkContract, AFrameThePresenterRefusesIsHandedBack) {
  Fixture fixture;
  ASSERT_TRUE(fixture.sink.Start(fixture.source).ok());
  fixture.presenter->RefuseFrames(absl::InternalError("device lost"));
  EXPECT_EQ(fixture.sink.RunFrame(MediaTime::FromMilliseconds(15)).code(),
            absl::StatusCode::kInternal);
  EXPECT_EQ(fixture.source->Refused(), 1);
  EXPECT_EQ(fixture.source->LastRefused(), MediaTime::FromMilliseconds(10));
}

TEST(DesktopVideoSinkContract, AFrameThatCannotBePreparedIsHandedBack) {
  Fixture fixture;
  fixture.source->ReturnFramesWithoutSurfaces();
  ASSERT_TRUE(fixture.sink.Start(fixture.source).ok());
  EXPECT_EQ(fixture.sink.RunFrame(MediaTime::FromMilliseconds(15)).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(fixture.source->Refused(), 1);
  EXPECT_EQ(fixture.source->LastRefused(), MediaTime::FromMilliseconds(10));
  EXPECT_EQ(fixture.sink.PlaybackQuality().dropped_frames, 1U);
}

TEST(DesktopVideoSinkContract,
     AFrameThePresenterDropsWithoutAnErrorIsHandedBack) {
  Fixture fixture;
  ASSERT_TRUE(fixture.sink.Start(fixture.source).ok());
  fixture.presenter->DropFramesSilently();
  EXPECT_TRUE(fixture.sink.RunFrame(MediaTime::FromMilliseconds(15)).ok());
  EXPECT_EQ(fixture.source->Refused(), 1);
  EXPECT_EQ(fixture.source->LastRefused(), MediaTime::FromMilliseconds(10));
}

TEST(DesktopVideoSinkContract, APresentedFrameIsNotHandedBack) {
  Fixture fixture;
  ASSERT_TRUE(fixture.sink.Start(fixture.source).ok());
  ASSERT_TRUE(fixture.sink.RunFrame(MediaTime::FromMilliseconds(15)).ok());
  EXPECT_EQ(fixture.source->Refused(), 0);
}

}
}
