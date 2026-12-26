#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <vector>

#include "absl/status/statusor.h"
#include "gpu_test_environment.h"
#include "offscreen_presenter.h"
#include "penumbra/desktop/video/ambient_fill.h"
#include "penumbra/desktop/video/color_conversion.h"
#include "penumbra/desktop/video/gpu_presenter.h"
#include "penumbra/desktop/video/overlay_frame.h"
#include "penumbra/desktop/video/presenter.h"
#include "penumbra/desktop/video/video_geometry.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/stream_info.h"
#include "test_frames.h"

namespace penumbra::desktop {
namespace {

using testing::AvailableBackends;
using testing::CreateOffscreenPresenter;
using testing::GpuTest;
using testing::OffscreenOptions;
using testing::OffscreenPresenter;
using testing::PresenterBackend;
using testing::TestFrame;

constexpr int kTolerance = 6;
constexpr int32_t kBoxWidth = 320;
constexpr int32_t kBoxHeight = 180;
constexpr int32_t kFrameWidth = 320;
constexpr int32_t kFrameHeight = 120;
constexpr int32_t kLetterboxRow = 10;
constexpr int32_t kPictureRow = 90;
constexpr int32_t kColumn = 70;
constexpr VideoColour kFill{.red = 40, .green = 80, .blue = 120, .alpha = 255};
constexpr uint16_t kWhiteCode = 235;
constexpr uint16_t kBlackCode = 16;
constexpr uint16_t kNeutralChroma = 128;

struct Pixel {
  int red = 0;
  int green = 0;
  int blue = 0;
};

Pixel PixelAt(const RgbaImage& image, int32_t x, int32_t y) {
  const size_t offset =
      ((static_cast<size_t>(y) * static_cast<size_t>(image.size.width)) +
       static_cast<size_t>(x)) *
      4;
  return Pixel{.red = image.pixels.at(offset),
               .green = image.pixels.at(offset + 1),
               .blue = image.pixels.at(offset + 2)};
}

void ExpectNear(const Pixel& actual, int red, int green, int blue,
                const char* what) {
  EXPECT_LE(std::abs(actual.red - red), kTolerance) << what;
  EXPECT_LE(std::abs(actual.green - green), kTolerance) << what;
  EXPECT_LE(std::abs(actual.blue - blue), kTolerance) << what;
}

ColorSpace Bt709() {
  ColorSpace color;
  color.primaries = 1;
  color.transfer = 1;
  color.matrix = 1;
  return color;
}

TestFrame MakeGreyFrame(uint16_t code, int64_t index) {
  TestFrame frame(PixelFormat::kI420, kFrameWidth, kFrameHeight, Bt709());
  for (int32_t y = 0; y < kFrameHeight; ++y) {
    for (int32_t x = 0; x < kFrameWidth; ++x) {
      frame.SetLuma(x, y, code);
    }
  }
  for (int32_t y = 0; y < frame.Layout().chroma_height; ++y) {
    for (int32_t x = 0; x < frame.Layout().chroma_width; ++x) {
      frame.SetChroma(x, y, kNeutralChroma, kNeutralChroma);
    }
  }
  frame.Frame().presentation_time = MediaTime::FromMilliseconds(index * 40);
  return frame;
}

class AmbientGoldenTest : public ::testing::TestWithParam<PresenterBackend> {
 protected:
  void SetUp() override {
    OffscreenOptions options;
    options.logical_size = testing::Size(kBoxWidth, kBoxHeight);
    options.ambient.conditions = [this] { return conditions_; };
    options.ambient.clock_ns = [this] { return now_ns_; };
    presenter_ = CreateOffscreenPresenter(GetParam(), options);
    if (presenter_ == nullptr) {
      GTEST_SKIP() << "The presenter is unavailable";
    }
  }

  void Present(const TestFrame* frame, uint64_t source,
               VideoFillMode mode = VideoFillMode::kAmbient) {
    PresentRequest request;
    request.frame = frame == nullptr ? nullptr : &frame->Frame();
    request.fill = {.mode = mode, .colour = kFill};
    request.source = source;
    ASSERT_TRUE(presenter_->Get().Present(request).ok());
  }

  void Advance(int64_t ns) { now_ns_ += ns; }

  Pixel At(int32_t x, int32_t y) {
    const absl::StatusOr<RgbaImage> image = presenter_->ReadbackTarget();
    EXPECT_TRUE(image.ok());
    return image.ok() ? PixelAt(*image, x, y) : Pixel{};
  }

  Pixel Letterbox() { return At(kColumn, kLetterboxRow); }

  void ExpectSolid(const char* what) {
    const Pixel pixel = Letterbox();
    EXPECT_EQ(pixel.red, kFill.red) << what;
    EXPECT_EQ(pixel.green, kFill.green) << what;
    EXPECT_EQ(pixel.blue, kFill.blue) << what;
  }

  void ExpectWhite(const char* what) {
    ExpectNear(Letterbox(), 255, 255, 255, what);
  }

  void Settle(const TestFrame& frame, uint64_t source) {
    Present(&frame, source);
    Advance(kAmbientFadeInNs);
    Present(nullptr, source);
  }

  AmbientConditions conditions_;
  int64_t now_ns_ = 1'000'000'000;
  std::unique_ptr<OffscreenPresenter> presenter_;
};

TEST_P(AmbientGoldenTest, TheLetterboxFadesFromSolidToTheCroppedPicture) {
  const TestFrame frame =
      testing::MakeColourBarFrame(PixelFormat::kI420, kFrameWidth, kFrameHeight,
                                  Bt709(), MatrixStandard::kBt709);
  Present(&frame, 1);
  ExpectSolid("first presentation");
  Advance(kAmbientFadeInNs / 2);
  Present(nullptr, 1);
  ExpectNear(Letterbox(), 20, 168, 188, "half way");
  Advance(kAmbientFadeInNs);
  Present(nullptr, 1);
  ExpectNear(At(70, kLetterboxRow), 0, 255, 255, "cyan above");
  ExpectNear(At(70, kBoxHeight - kLetterboxRow), 0, 255, 255, "cyan below");
  ExpectNear(At(250, kLetterboxRow), 255, 0, 0, "red above");
  ExpectNear(At(60, kPictureRow), 255, 255, 0, "the picture is on top");
}

TEST_P(AmbientGoldenTest, ARotatedPictureFillsThePillarboxWithItsUprightCrop) {
  const TestFrame frame =
      testing::MakeColourBarFrame(PixelFormat::kI420, kFrameWidth, kFrameHeight,
                                  Bt709(), MatrixStandard::kBt709);
  const auto present = [this](const TestFrame* next) {
    PresentRequest request;
    request.frame = next == nullptr ? nullptr : &next->Frame();
    request.rotation = VideoRotation::k90;
    request.fill = {.mode = VideoFillMode::kAmbient, .colour = kFill};
    request.source = 1;
    ASSERT_TRUE(presenter_->Get().Present(request).ok());
  };
  present(&frame);
  Advance(kAmbientFadeInNs);
  present(nullptr);
  Advance(kAmbientFadeInNs);
  present(nullptr);
  ExpectNear(At(20, kLetterboxRow), 0, 255, 0, "green beside the top");
  ExpectNear(At(300, kBoxHeight - kLetterboxRow), 255, 0, 255,
             "magenta beside the bottom");
  ExpectNear(At(160, 30), 255, 255, 0, "the picture is on top");
}

TEST_P(AmbientGoldenTest, AnExtendedRangeTargetShowsTheSameFill) {
  constexpr double kTolerance = 3.0 / 255.0;
  OffscreenOptions options;
  options.logical_size = testing::Size(kBoxWidth, kBoxHeight);
  options.display_gamut = OverlayGamut::kDisplayP3;
  options.ambient.conditions = [this] { return conditions_; };
  options.ambient.clock_ns = [this] { return now_ns_; };
  presenter_ = CreateOffscreenPresenter(GetParam(), options);
  if (presenter_ == nullptr ||
      presenter_->Get().Capabilities().overlay_gamut == OverlayGamut::kSrgb) {
    GTEST_SKIP() << "No extended-range target";
  }
  const TestFrame white = MakeGreyFrame(kWhiteCode, 0);
  Settle(white, 1);
  const absl::StatusOr<testing::ExtendedPixels> image =
      presenter_->ReadbackExtendedTarget();
  ASSERT_TRUE(image.ok()) << image.status();
  const size_t offset = ((static_cast<size_t>(kLetterboxRow) *
                          static_cast<size_t>(image->size.width)) +
                         static_cast<size_t>(kColumn)) *
                        4;
  for (size_t channel = 0; channel < 3; ++channel) {
    EXPECT_NEAR(image->rgba.at(offset + channel), 1.0, kTolerance)
        << "channel " << channel;
  }
}

TEST_P(AmbientGoldenTest, ANewSampleCrossFadesFromTheLastOne) {
  const TestFrame white = MakeGreyFrame(kWhiteCode, 0);
  const TestFrame black = MakeGreyFrame(kBlackCode, 1);
  Settle(white, 1);
  ExpectWhite("settled");
  Present(&black, 1);
  ExpectWhite("the new sample starts transparent");
  Advance(kAmbientCrossFadeNs / 2);
  Present(nullptr, 1);
  ExpectNear(Letterbox(), 128, 128, 128, "half way");
  Advance(kAmbientCrossFadeNs);
  Present(nullptr, 1);
  ExpectNear(Letterbox(), 0, 0, 0, "arrived");
}

TEST_P(AmbientGoldenTest, AProtectedLoadIsSolidAndLeavesNothingBehind) {
  const TestFrame white = MakeGreyFrame(kWhiteCode, 0);
  const TestFrame secret = MakeGreyFrame(kWhiteCode, 1);
  Settle(white, 1);
  ExpectWhite("clear content");
  Present(&secret, 2, VideoFillMode::kSolid);
  ExpectSolid("the first protected frame");
  Present(nullptr, 3);
  ExpectSolid("the next load before its first frame");
  Advance(kAmbientFadeInNs);
  Present(nullptr, 3);
  ExpectSolid("still no frame of this load");
  const TestFrame black = MakeGreyFrame(kBlackCode, 0);
  Present(&black, 3);
  ExpectSolid("a fresh sample starts from solid");
  Advance(kAmbientFadeInNs);
  Present(nullptr, 3);
  ExpectNear(Letterbox(), 0, 0, 0, "only the new load shows");
}

TEST_P(AmbientGoldenTest, AConditionDrawsSolidOnTheNextPresentation) {
  const TestFrame white = MakeGreyFrame(kWhiteCode, 0);
  Settle(white, 1);
  ExpectWhite("settled");
  conditions_.thermal_pressure = true;
  Present(nullptr, 1);
  ExpectSolid("thermal pressure");
  conditions_ = AmbientConditions{};
  Present(nullptr, 1);
  ExpectSolid("the fresh sample starts from solid");
  Advance(kAmbientFadeInNs);
  Present(nullptr, 1);
  ExpectWhite("eligible again");
}

TEST_P(AmbientGoldenTest, ReleasesItsImagesWhileSolid) {
  const TestFrame white = MakeGreyFrame(kWhiteCode, 0);
  Settle(white, 1);
  const int64_t with_ambient = presenter_->LiveObjects()();
  Present(nullptr, 1, VideoFillMode::kSolid);
  EXPECT_EQ(presenter_->LiveObjects()(), with_ambient - 1);
}

INSTANTIATE_TEST_SUITE_P(Backends, AmbientGoldenTest,
                         ::testing::ValuesIn(AvailableBackends()),
                         [](const auto& info) {
                           return testing::BackendName(info.param);
                         });

constexpr uint8_t kBt2020Code = 9;
constexpr uint8_t kPqCode = 16;

TestFrame MakeBrightPqFrame() {
  ColorSpace color;
  color.primaries = kBt2020Code;
  color.matrix = kBt2020Code;
  color.transfer = kPqCode;
  TestFrame frame(PixelFormat::kP010, kFrameWidth, kFrameHeight, color);
  for (int32_t y = 0; y < kFrameHeight; ++y) {
    for (int32_t x = 0; x < kFrameWidth; ++x) {
      frame.SetLuma(x, y, 940);
    }
  }
  for (int32_t y = 0; y < frame.Layout().chroma_height; ++y) {
    for (int32_t x = 0; x < frame.Layout().chroma_width; ++x) {
      frame.SetChroma(x, y, 512, 512);
    }
  }
  return frame;
}

class AmbientHdrTest : public GpuTest {
 protected:
  GpuPresenterOptions Options() {
    GpuPresenterOptions options;
    options.offscreen_logical_size = testing::Size(kBoxWidth, kBoxHeight);
    options.ambient.conditions = [] { return AmbientConditions{}; };
    options.ambient.clock_ns = [this] { return now_ns_; };
    return options;
  }

  void Settle(GpuPresenter& presenter, const TestFrame& frame) {
    PresentRequest request;
    request.frame = &frame.Frame();
    request.fill = {.mode = VideoFillMode::kAmbient, .colour = {}};
    request.source = 1;
    ASSERT_TRUE(presenter.Present(request).ok());
    now_ns_ += kAmbientFadeInNs;
    request.frame = nullptr;
    ASSERT_TRUE(presenter.Present(request).ok());
  }

  int64_t now_ns_ = 1'000'000'000;
};

TEST_F(AmbientHdrTest, AnExtendedLinearTargetKeepsTheFillAtSdrWhite) {
  constexpr float kWhiteLevel = 2.0F;
  GpuPresenterOptions options = Options();
  options.offscreen_extended_linear = true;
  options.offscreen_sdr_white_level = kWhiteLevel;
  options.offscreen_hdr_headroom = 4.0F;
  auto presenter = CreatePresenter(options);
  if (presenter == nullptr ||
      !presenter->Capabilities().extended_linear_output) {
    GTEST_SKIP() << "No extended linear target";
  }
  const TestFrame frame = MakeBrightPqFrame();
  Settle(*presenter, frame);
  const absl::StatusOr<LinearRgbaImage> image =
      presenter->ReadbackLinearTarget();
  ASSERT_TRUE(image.ok());
  const size_t letterbox =
      ((static_cast<size_t>(kLetterboxRow) * kBoxWidth) + kColumn) * 4;
  const size_t picture =
      ((static_cast<size_t>(kPictureRow) * kBoxWidth) + kColumn) * 4;
  for (size_t channel = 0; channel < 3; ++channel) {
    EXPECT_LE(image->pixels.at(letterbox + channel), kWhiteLevel * 1.01F);
    EXPECT_GT(image->pixels.at(letterbox + channel), kWhiteLevel * 0.5F);
    EXPECT_GT(image->pixels.at(picture + channel), kWhiteLevel);
  }
}

TEST_F(AmbientHdrTest, AnHdr10TargetKeepsTheFillAtReferenceWhite) {
  GpuPresenterOptions options = Options();
  options.offscreen_hdr10 = true;
  auto presenter = CreatePresenter(options);
  if (presenter == nullptr || !presenter->Capabilities().hdr10_output) {
    GTEST_SKIP() << "No HDR10 target";
  }
  const TestFrame frame = MakeBrightPqFrame();
  Settle(*presenter, frame);
  const absl::StatusOr<RgbaImage> image = presenter->ReadbackTarget();
  ASSERT_TRUE(image.ok());
  constexpr int kReferenceWhiteCode = 148;
  const Pixel letterbox = PixelAt(*image, kColumn, kLetterboxRow);
  const Pixel picture = PixelAt(*image, kColumn, kPictureRow);
  EXPECT_LE(letterbox.green, kReferenceWhiteCode + kTolerance);
  EXPECT_GT(letterbox.green, kReferenceWhiteCode / 2);
  EXPECT_GT(picture.green, kReferenceWhiteCode + kTolerance);
}

}
}
