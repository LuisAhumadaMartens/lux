#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "gpu_test_environment.h"
#include "offscreen_presenter.h"
#include "overlay_quads.h"
#include "penumbra/desktop/video/color_conversion.h"
#include "penumbra/desktop/video/gpu_presenter.h"
#include "penumbra/desktop/video/overlay_frame.h"
#include "penumbra/desktop/video/presentation_timing.h"
#include "penumbra/desktop/video/presenter.h"
#include "penumbra/desktop/video/tone_mapping.h"
#include "penumbra/desktop/video/video_geometry.h"
#include "penumbra/desktop/video/video_sink.h"
#include "penumbra/interface/components.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/stream_info.h"
#include "test_frames.h"

#ifdef __APPLE__
#include "core_video_buffers.h"
#include "penumbra/desktop/video/metal_presenter.h"
#endif

namespace penumbra::desktop {
namespace {

using testing::AvailableBackends;
using testing::CreateOffscreenPresenter;
using testing::GpuTest;
using testing::MakeColourBarFrame;
using testing::OffscreenOptions;
using testing::OffscreenPresenter;
using testing::OverlayQuads;
using testing::PresenterBackend;
using testing::TestFrame;

constexpr int kColourBarTolerance = 4;
constexpr int kGoldenMaxTolerance = 4;
constexpr double kGoldenMeanTolerance = 1.0;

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

double DecodeComponent(uint16_t code, int bit_depth, bool full_range,
                       bool chroma) {
  const auto scale = static_cast<double>(1 << (bit_depth - 8));
  if (full_range) {
    const auto span = static_cast<double>((1 << bit_depth) - 1);
    return chroma ? (code - (128.0 * scale)) / span : code / span;
  }
  if (chroma) {
    return (code - (128.0 * scale)) / (224.0 * scale);
  }
  return (code - (16.0 * scale)) / (219.0 * scale);
}

double Interpolate(const TestFrame& frame, double chroma_x, double chroma_y,
                   size_t component) {
  const int32_t last_x = frame.Layout().chroma_width - 1;
  const int32_t last_y = frame.Layout().chroma_height - 1;
  const double x = std::clamp(chroma_x, 0.0, static_cast<double>(last_x));
  const double y = std::clamp(chroma_y, 0.0, static_cast<double>(last_y));
  const auto x0 = static_cast<int32_t>(std::floor(x));
  const auto y0 = static_cast<int32_t>(std::floor(y));
  const int32_t x1 = std::min(x0 + 1, last_x);
  const int32_t y1 = std::min(y0 + 1, last_y);
  const double fx = x - x0;
  const double fy = y - y0;
  const auto code = [&](int32_t cx, int32_t cy) {
    return static_cast<double>(frame.ChromaCodes(cx, cy).at(component));
  };
  return (((code(x0, y0) * (1 - fx)) + (code(x1, y0) * fx)) * (1 - fy)) +
         (((code(x0, y1) * (1 - fx)) + (code(x1, y1) * fx)) * fy);
}

RgbaImage ReferenceRender(const TestFrame& frame) {
  const DecodedVideoFrame& decoded = frame.Frame();
  const ColorSpace& color = decoded.color;
  const int bit_depth = frame.Layout().bit_depth;
  const MatrixStandard standard =
      ResolveMatrixStandard(color.matrix, decoded.width, decoded.height);
  const LumaWeights weights = WeightsOf(standard);
  const double green_weight = 1.0 - weights.red - weights.blue;
  const ChromaSiting siting = ResolveChromaSiting(color.chroma_siting);
  const double offset_x = siting == ChromaSiting::kCenter ? 0.5 : 0.0;
  const double offset_y = siting == ChromaSiting::kTopLeft ? 0.0 : 0.5;
  RgbaImage image;
  image.size = testing::Size(decoded.width, decoded.height);
  image.pixels.resize(static_cast<size_t>(decoded.width) *
                      static_cast<size_t>(decoded.height) * 4);
  for (int32_t y = 0; y < decoded.height; ++y) {
    for (int32_t x = 0; x < decoded.width; ++x) {
      const double luma = DecodeComponent(frame.LumaCode(x, y), bit_depth,
                                          color.full_range, false);
      const double chroma_x = (x - offset_x) / 2.0;
      const double chroma_y = (y - offset_y) / 2.0;
      const double blue = DecodeComponent(
          static_cast<uint16_t>(
              std::lround(Interpolate(frame, chroma_x, chroma_y, 0))),
          bit_depth, color.full_range, true);
      const double red = DecodeComponent(
          static_cast<uint16_t>(
              std::lround(Interpolate(frame, chroma_x, chroma_y, 1))),
          bit_depth, color.full_range, true);
      const double r = luma + (2.0 * (1.0 - weights.red) * red);
      const double b = luma + (2.0 * (1.0 - weights.blue) * blue);
      const double g =
          (luma - (weights.red * r) - (weights.blue * b)) / green_weight;
      const std::array<double, 3> rgb = {r, g, b};
      const size_t offset =
          ((static_cast<size_t>(y) * static_cast<size_t>(decoded.width)) +
           static_cast<size_t>(x)) *
          4;
      for (size_t channel = 0; channel < 3; ++channel) {
        image.pixels.at(offset + channel) = static_cast<uint8_t>(
            std::lround(std::clamp(rgb.at(channel), 0.0, 1.0) * 255.0));
      }
      image.pixels.at(offset + 3) = 255;
    }
  }
  return image;
}

TestFrame MakeDetailFrame(PixelFormat format, const ColorSpace& color) {
  constexpr int32_t kWidth = 64;
  constexpr int32_t kHeight = 48;
  TestFrame frame(format, kWidth, kHeight, color);
  const int bit_depth = frame.Layout().bit_depth;
  const int scale = 1 << (bit_depth - 8);
  uint32_t state = 12345;
  const auto next = [&state]() {
    state = (state * 1664525U) + 1013904223U;
    return state >> 24;
  };
  for (int32_t y = 0; y < kHeight; ++y) {
    for (int32_t x = 0; x < kWidth; ++x) {
      const bool checker = ((x / 4) + (y / 4)) % 2 == 0;
      const int base = color.full_range ? 0 : 16;
      const int span = color.full_range ? 255 : 219;
      const int ramp = base + ((span * x) / (kWidth - 1));
      const int code = checker ? ramp : base + (span - (ramp - base));
      frame.SetLuma(x, y, static_cast<uint16_t>(code * scale));
    }
  }
  for (int32_t y = 0; y < frame.Layout().chroma_height; ++y) {
    for (int32_t x = 0; x < frame.Layout().chroma_width; ++x) {
      const int blue = 64 + static_cast<int>(next() % 128U);
      const int red = 64 + static_cast<int>(next() % 128U);
      frame.SetChroma(x, y, static_cast<uint16_t>(blue * scale),
                      static_cast<uint16_t>(red * scale));
    }
  }
  return frame;
}

void ExpectWithin(const RgbaImage& actual, const RgbaImage& expected,
                  int max_tolerance, double mean_tolerance) {
  ASSERT_EQ(actual.size, expected.size);
  int worst = 0;
  double total = 0;
  size_t samples = 0;
  for (size_t index = 0; index < actual.pixels.size(); ++index) {
    if (index % 4 == 3) {
      continue;
    }
    const int difference =
        std::abs(static_cast<int>(actual.pixels.at(index)) -
                 static_cast<int>(expected.pixels.at(index)));
    worst = std::max(worst, difference);
    total += difference;
    ++samples;
  }
  EXPECT_LE(worst, max_tolerance);
  EXPECT_LE(total / static_cast<double>(samples), mean_tolerance);
}

std::unique_ptr<OffscreenPresenter> CreateSized(
    PresenterBackend backend, PixelSize size,
    ScalingFilter filter = ScalingFilter::kLinear) {
  OffscreenOptions options;
  options.logical_size = size;
  options.scaling_filter = filter;
  return CreateOffscreenPresenter(backend, options);
}

RgbaImage Render(OffscreenPresenter& presenter, const TestFrame& frame,
                 Rational sar = Rational::Of(1, 1)) {
  PresentRequest request;
  request.frame = &frame.Frame();
  request.sample_aspect_ratio = sar;
  EXPECT_TRUE(presenter.Get().Present(request).ok());
  absl::StatusOr<RgbaImage> image = presenter.ReadbackTarget();
  EXPECT_TRUE(image.ok());
  return image.ok() ? *std::move(image) : RgbaImage{};
}

std::string BackendCaseName(
    const ::testing::TestParamInfo<PresenterBackend>& info) {
  return testing::BackendName(info.param);
}

template <typename Param>
std::string BackendTupleName(
    const ::testing::TestParamInfo<std::tuple<PresenterBackend, Param>>& info) {
  return testing::BackendName(std::get<0>(info.param)) + "_" +
         std::to_string(info.index);
}

class VideoGoldenTest : public ::testing::TestWithParam<PresenterBackend> {
 protected:
  static std::unique_ptr<OffscreenPresenter> CreateSized(
      PixelSize size, ScalingFilter filter = ScalingFilter::kLinear) {
    return penumbra::desktop::CreateSized(GetParam(), size, filter);
  }
};

class SdlGpuTest : public GpuTest {
 protected:
  static std::unique_ptr<GpuPresenter> CreateSized(PixelSize size) {
    GpuPresenterOptions options;
    options.offscreen_logical_size = size;
    return CreatePresenter(options);
  }
};

struct BarCase {
  PixelFormat format;
  MatrixStandard standard;
  uint8_t matrix_code;
  bool full_range;
};

class ColourBarTest
    : public ::testing::TestWithParam<std::tuple<PresenterBackend, BarCase>> {};

TEST_P(ColourBarTest, RendersReferenceRgbWithinTolerance) {
  const PresenterBackend backend = std::get<0>(GetParam());
  const BarCase& test = std::get<1>(GetParam());
  auto presenter = CreateSized(backend, testing::Size(128, 32));
  if (presenter == nullptr) {
    GTEST_SKIP() << "The presenter is unavailable";
  }
  ColorSpace color;
  color.matrix = test.matrix_code;
  color.full_range = test.full_range;
  const TestFrame frame =
      MakeColourBarFrame(test.format, 128, 32, color, test.standard);
  const RgbaImage image = Render(*presenter, frame);
  ASSERT_EQ(image.size, (testing::Size(128, 32)));
  for (size_t bar = 0; bar < testing::ColourBars().size(); ++bar) {
    const testing::Rgb& expected = testing::ColourBars().at(bar);
    const Pixel actual =
        PixelAt(image, (static_cast<int32_t>(bar) * 16) + 8, 16);
    EXPECT_NEAR(actual.red, expected.red * 255.0, kColourBarTolerance) << bar;
    EXPECT_NEAR(actual.green, expected.green * 255.0, kColourBarTolerance)
        << bar;
    EXPECT_NEAR(actual.blue, expected.blue * 255.0, kColourBarTolerance) << bar;
  }
}

INSTANTIATE_TEST_SUITE_P(
    Bt601AndBt709LimitedAndFull, ColourBarTest,
    ::testing::Combine(
        ::testing::ValuesIn(AvailableBackends()),
        ::testing::Values(
            BarCase{PixelFormat::kI420, MatrixStandard::kBt601, 6, false},
            BarCase{PixelFormat::kI420, MatrixStandard::kBt601, 6, true},
            BarCase{PixelFormat::kI420, MatrixStandard::kBt709, 1, false},
            BarCase{PixelFormat::kI420, MatrixStandard::kBt709, 1, true},
            BarCase{PixelFormat::kNv12, MatrixStandard::kBt601, 6, false},
            BarCase{PixelFormat::kNv12, MatrixStandard::kBt709, 1, true},
            BarCase{PixelFormat::kP010, MatrixStandard::kBt601, 6, false},
            BarCase{PixelFormat::kP010, MatrixStandard::kBt709, 1, false},
            BarCase{PixelFormat::kP010, MatrixStandard::kBt709, 1, true})),
    BackendTupleName<BarCase>);

TEST_P(VideoGoldenTest, WrongMatrixTagIsDetectable) {
  auto presenter = CreateSized(testing::Size(128, 32));
  if (presenter == nullptr) {
    GTEST_SKIP() << "The presenter is unavailable";
  }
  ColorSpace tagged;
  tagged.matrix = 1;
  const TestFrame frame = MakeColourBarFrame(PixelFormat::kI420, 128, 32,
                                             tagged, MatrixStandard::kBt601);
  const RgbaImage image = Render(*presenter, frame);
  const Pixel red = PixelAt(image, (5 * 16) + 8, 16);
  EXPECT_GT(std::abs(red.green - 0), kColourBarTolerance);
}

struct GoldenCase {
  PixelFormat format;
  uint8_t matrix_code;
  bool full_range;
  ChromaSiting siting;
};

class GoldenFrameTest : public ::testing::TestWithParam<
                            std::tuple<PresenterBackend, GoldenCase>> {};

TEST_P(GoldenFrameTest, MatchesCpuReferenceFrame) {
  const PresenterBackend backend = std::get<0>(GetParam());
  const GoldenCase& test = std::get<1>(GetParam());
  auto presenter = CreateSized(backend, testing::Size(64, 48));
  if (presenter == nullptr) {
    GTEST_SKIP() << "The presenter is unavailable";
  }
  ColorSpace color;
  color.matrix = test.matrix_code;
  color.full_range = test.full_range;
  color.chroma_siting = test.siting;
  const TestFrame frame = MakeDetailFrame(test.format, color);
  const RgbaImage actual = Render(*presenter, frame);
  const RgbaImage expected = ReferenceRender(frame);
  ExpectWithin(actual, expected, kGoldenMaxTolerance, kGoldenMeanTolerance);
}

INSTANTIATE_TEST_SUITE_P(
    FormatsRangesAndSiting, GoldenFrameTest,
    ::testing::Combine(
        ::testing::ValuesIn(AvailableBackends()),
        ::testing::Values(
            GoldenCase{PixelFormat::kI420, 1, false, ChromaSiting::kLeft},
            GoldenCase{PixelFormat::kI420, 1, false, ChromaSiting::kCenter},
            GoldenCase{PixelFormat::kI420, 6, true, ChromaSiting::kTopLeft},
            GoldenCase{PixelFormat::kNv12, 1, false,
                       ChromaSiting::kUnspecified},
            GoldenCase{PixelFormat::kNv12, 6, true, ChromaSiting::kCenter},
            GoldenCase{PixelFormat::kP010, 1, false, ChromaSiting::kLeft},
            GoldenCase{PixelFormat::kI010, 1, false, ChromaSiting::kLeft},
            GoldenCase{PixelFormat::kI010, 9, true, ChromaSiting::kTopLeft},
            GoldenCase{PixelFormat::kP010, 9, true, ChromaSiting::kTopLeft})),
    BackendTupleName<GoldenCase>);

TEST_P(VideoGoldenTest, ChromaSitingChangesTheRenderedFrame) {
  auto presenter = CreateSized(testing::Size(64, 48));
  if (presenter == nullptr) {
    GTEST_SKIP() << "The presenter is unavailable";
  }
  ColorSpace left;
  left.matrix = 1;
  left.chroma_siting = ChromaSiting::kLeft;
  ColorSpace center = left;
  center.chroma_siting = ChromaSiting::kCenter;
  const TestFrame left_frame = MakeDetailFrame(PixelFormat::kI420, left);
  const TestFrame center_frame = MakeDetailFrame(PixelFormat::kI420, center);
  const RgbaImage left_image = Render(*presenter, left_frame);
  const RgbaImage center_image = Render(*presenter, center_frame);
  const RgbaImage center_reference = ReferenceRender(center_frame);
  int differing = 0;
  for (size_t index = 0; index < left_image.pixels.size(); ++index) {
    if (std::abs(static_cast<int>(left_image.pixels[index]) -
                 static_cast<int>(center_image.pixels[index])) > 8) {
      ++differing;
    }
  }
  EXPECT_GT(differing, 100);
  ExpectWithin(center_image, center_reference, kGoldenMaxTolerance,
               kGoldenMeanTolerance);
}

TEST_P(VideoGoldenTest, AnamorphicClipUsesDisplayAspectRatio) {
  auto presenter = CreateSized(testing::Size(800, 480));
  if (presenter == nullptr) {
    GTEST_SKIP() << "The presenter is unavailable";
  }
  ColorSpace color;
  color.matrix = 6;
  const TestFrame frame = MakeColourBarFrame(PixelFormat::kI420, 720, 480,
                                             color, MatrixStandard::kBt601);
  const RgbaImage anamorphic = Render(*presenter, frame, Rational::Of(8, 9));
  EXPECT_EQ(PixelAt(anamorphic, 80 - 3, 240).red, 0);
  EXPECT_EQ(PixelAt(anamorphic, 80 - 3, 240).blue, 0);
  EXPECT_GT(PixelAt(anamorphic, 80 + 3, 240).green, 200);
  EXPECT_GT(PixelAt(anamorphic, 240 - 4, 240).red, 200);
  EXPECT_LT(PixelAt(anamorphic, 240 + 4, 240).red, 50);

  const RgbaImage square = Render(*presenter, frame, Rational::Of(1, 1));
  EXPECT_EQ(PixelAt(square, 40 - 3, 240).green, 0);
  EXPECT_GT(PixelAt(square, 40 + 3, 240).green, 200);
  EXPECT_GT(PixelAt(square, 220 - 4, 240).red, 200);
  EXPECT_LT(PixelAt(square, 220 + 4, 240).red, 50);
}

TEST_P(VideoGoldenTest, WideFrameIsLetterboxed) {
  auto presenter = CreateSized(testing::Size(320, 320));
  if (presenter == nullptr) {
    GTEST_SKIP() << "The presenter is unavailable";
  }
  ColorSpace color;
  color.matrix = 1;
  const TestFrame frame = MakeColourBarFrame(PixelFormat::kNv12, 160, 90, color,
                                             MatrixStandard::kBt709);
  const RgbaImage image = Render(*presenter, frame);
  EXPECT_EQ(PixelAt(image, 100, 60).green, 0);
  EXPECT_GT(PixelAt(image, 20, 160).green, 200);
  EXPECT_EQ(PixelAt(image, 100, 260).green, 0);
  EXPECT_GT(PixelAt(image, 100, 72).green, 200);
  EXPECT_GT(PixelAt(image, 100, 248).green, 200);
}

TEST_P(VideoGoldenTest, BoundsRestrictTheVideoRectangle) {
  auto presenter = CreateSized(testing::Size(200, 200));
  if (presenter == nullptr) {
    GTEST_SKIP() << "The presenter is unavailable";
  }
  ColorSpace color;
  color.matrix = 1;
  const TestFrame frame = MakeColourBarFrame(PixelFormat::kI420, 64, 64, color,
                                             MatrixStandard::kBt709);
  PresentRequest request;
  request.frame = &frame.Frame();
  request.bounds = testing::Rect(100, 100, 100, 100);
  ASSERT_TRUE(presenter->Get().Present(request).ok());
  const RgbaImage image = *presenter->ReadbackTarget();
  EXPECT_EQ(PixelAt(image, 50, 50).green, 0);
  EXPECT_GT(PixelAt(image, 106, 150).green, 200);
}

TEST_P(VideoGoldenTest, ScalingFilterSelectsInterpolation) {
  auto presenter = CreateSized(testing::Size(16, 16), ScalingFilter::kNearest);
  if (presenter == nullptr) {
    GTEST_SKIP() << "The presenter is unavailable";
  }
  ColorSpace color;
  color.full_range = true;
  color.matrix = 1;
  TestFrame frame(PixelFormat::kI420, 4, 4, color);
  for (int32_t y = 0; y < 4; ++y) {
    for (int32_t x = 0; x < 4; ++x) {
      frame.SetLuma(x, y, (x + y) % 2 == 0 ? 255 : 0);
    }
  }
  for (int32_t y = 0; y < 2; ++y) {
    for (int32_t x = 0; x < 2; ++x) {
      frame.SetChroma(x, y, 128, 128);
    }
  }
  const RgbaImage nearest = Render(*presenter, frame);
  EXPECT_EQ(PixelAt(nearest, 0, 0).red, PixelAt(nearest, 3, 0).red);
  EXPECT_EQ(PixelAt(nearest, 4, 0).red, PixelAt(nearest, 7, 0).red);
  EXPECT_NE(PixelAt(nearest, 3, 0).red, PixelAt(nearest, 4, 0).red);

  ASSERT_TRUE(presenter->Get().SetScalingFilter(ScalingFilter::kLinear).ok());
  const RgbaImage linear = Render(*presenter, frame);
  const int middle = PixelAt(linear, 5, 0).red;
  EXPECT_GT(middle, 5);
  EXPECT_LT(middle, 250);
}

TEST_P(VideoGoldenTest, OpaqueSurfaceMatchesCpuPlanes) {
  auto presenter = CreateSized(testing::Size(64, 48));
  if (presenter == nullptr) {
    GTEST_SKIP() << "The presenter is unavailable";
  }
  ColorSpace color;
  color.matrix = 1;
  const TestFrame cpu = MakeDetailFrame(PixelFormat::kNv12, color);
  const RgbaImage from_planes = Render(*presenter, cpu);

  absl::StatusOr<std::shared_ptr<const GpuSurfaceHandle>> surface =
      presenter->CreateTestSurface(cpu.Frame());
  ASSERT_TRUE(surface.ok()) << surface.status();
  DecodedVideoFrame opaque;
  opaque.format = PixelFormat::kOpaque;
  opaque.width = cpu.Frame().width;
  opaque.height = cpu.Frame().height;
  opaque.color = color;
  opaque.storage = MakeOpaqueStorage(*std::move(surface));
  PresentRequest request;
  request.frame = &opaque;
  ASSERT_TRUE(presenter->Get().Present(request).ok());
  const RgbaImage from_surface = *presenter->ReadbackTarget();
  ExpectWithin(from_surface, from_planes, 1, 0.1);
  EXPECT_EQ(presenter->Get().Capabilities().imported_surface_kinds.front(),
            SurfaceKind::kTexturePlanes);
}

TEST_P(VideoGoldenTest, OpaqueFrameWithoutSurfaceIsDropped) {
  auto presenter = CreateSized(testing::Size(32, 32));
  if (presenter == nullptr) {
    GTEST_SKIP() << "The presenter is unavailable";
  }
  DecodedVideoFrame opaque;
  opaque.format = PixelFormat::kOpaque;
  opaque.width = 16;
  opaque.height = 16;
  PresentRequest request;
  request.frame = &opaque;
  EXPECT_FALSE(presenter->Get().Present(request).ok());
  EXPECT_EQ(presenter->Get().Stats().dropped_frames, 1U);
  EXPECT_EQ(presenter->Get().Stats().presented_frames, 0U);
}

class RecordingObserver final : public PresenterObserver {
 public:
  void OnRefreshRateChanged(const RefreshRate& rate) override {
    last_rate = rate;
  }
  void OnPresented(const PresentRecord& record) override {
    records.push_back(record);
  }
  void OnPresentFeedback(const PresentFeedback& value) override {
    feedback.push_back(value);
  }

  RefreshRate last_rate;
  std::vector<PresentRecord> records;
  std::vector<PresentFeedback> feedback;
};

TEST_P(VideoGoldenTest, CountsPresentedAndDroppedFramesAndReportsTimestamps) {
  auto presenter = CreateSized(testing::Size(64, 64));
  if (presenter == nullptr) {
    GTEST_SKIP() << "The presenter is unavailable";
  }
  auto observer = std::make_shared<RecordingObserver>();
  presenter->Get().SetObserver(observer);
  ColorSpace color;
  color.matrix = 1;
  TestFrame frame = MakeColourBarFrame(PixelFormat::kI420, 64, 64, color,
                                       MatrixStandard::kBt709);
  for (int index = 0; index < 5; ++index) {
    frame.Frame().presentation_time =
        MediaTime::FromMilliseconds(static_cast<int64_t>(index) * 40);
    PresentRequest request;
    request.frame = &frame.Frame();
    ASSERT_TRUE(presenter->Get().Present(request).ok());
  }
  for (int index = 0; index < 3; ++index) {
    ASSERT_TRUE(presenter->Get().Present(PresentRequest{}).ok());
  }
  TestFrame broken(PixelFormat::kI420, 64, 64, color);
  broken.Frame().planes[0].data = nullptr;
  PresentRequest bad;
  bad.frame = &broken.Frame();
  EXPECT_FALSE(presenter->Get().Present(bad).ok());

  const PresenterStats stats = presenter->Get().Stats();
  EXPECT_EQ(stats.presented_frames, 5U);
  EXPECT_EQ(stats.repeated_refreshes, 3U);
  EXPECT_EQ(stats.dropped_frames, 1U);
  EXPECT_EQ(stats.last_presented_media_time, MediaTime::FromMilliseconds(160));
  ASSERT_EQ(observer->records.size(), 8U);
  EXPECT_TRUE(observer->records.front().new_frame);
  EXPECT_FALSE(observer->records.back().new_frame);
  EXPECT_LE(observer->records[0].submit_ticks_ns,
            observer->records[1].submit_ticks_ns);
  EXPECT_LE(observer->records[0].acquire_ticks_ns,
            observer->records[0].submit_ticks_ns);
  EXPECT_FALSE(observer->records[0].deadline_ticks_ns.has_value());
  EXPECT_TRUE(observer->feedback.empty());
  EXPECT_EQ(observer->records[0].video_rect, (testing::Rect(0, 0, 64, 64)));
}

TestFrame MakeQuadrantFrame(int32_t width, int32_t height) {
  ColorSpace color;
  color.matrix = 1;
  color.full_range = true;
  TestFrame frame(PixelFormat::kI420, width, height, color);
  const auto quadrant = [&](int32_t x, int32_t y) -> const testing::Rgb& {
    const size_t column = x < width / 2 ? 0 : 1;
    const size_t row = y < height / 2 ? 0 : 1;
    return testing::ColourBars().at((row * 2) + column);
  };
  for (int32_t y = 0; y < height; ++y) {
    for (int32_t x = 0; x < width; ++x) {
      const testing::Yuv yuv =
          testing::Encode(quadrant(x, y), MatrixStandard::kBt709);
      frame.SetLuma(x, y, testing::Quantize(yuv.luma, 8, false, true));
    }
  }
  for (int32_t y = 0; y < frame.Layout().chroma_height; ++y) {
    for (int32_t x = 0; x < frame.Layout().chroma_width; ++x) {
      const testing::Yuv yuv =
          testing::Encode(quadrant(2 * x, 2 * y), MatrixStandard::kBt709);
      frame.SetChroma(x, y,
                      testing::Quantize(yuv.blue_difference, 8, true, true),
                      testing::Quantize(yuv.red_difference, 8, true, true));
    }
  }
  return frame;
}

struct FitCase {
  VideoFit fit;
  int32_t frame_width;
  int32_t frame_height;
};

class FitGoldenTest
    : public ::testing::TestWithParam<std::tuple<PresenterBackend, FitCase>> {};

TEST_P(FitGoldenTest, MatchesTheIndependentCpuPlacement) {
  const PresenterBackend backend = std::get<0>(GetParam());
  const FitCase& test = std::get<1>(GetParam());
  constexpr int32_t kBoxWidth = 320;
  constexpr int32_t kBoxHeight = 180;
  auto presenter = CreateSized(backend, testing::Size(kBoxWidth, kBoxHeight));
  if (presenter == nullptr) {
    GTEST_SKIP() << "The presenter is unavailable";
  }
  const TestFrame frame =
      MakeQuadrantFrame(test.frame_width, test.frame_height);
  PresentRequest request;
  request.frame = &frame.Frame();
  request.fit = test.fit;
  auto observer = std::make_shared<RecordingObserver>();
  presenter->Get().SetObserver(observer);
  ASSERT_TRUE(presenter->Get().Present(request).ok());
  const absl::StatusOr<RgbaImage> read = presenter->ReadbackTarget();
  ASSERT_TRUE(read.ok());
  const RgbaImage& image = *read;
  ASSERT_EQ(image.size, (testing::Size(kBoxWidth, kBoxHeight)));

  const double scale_x = static_cast<double>(kBoxWidth) / test.frame_width;
  const double scale_y = static_cast<double>(kBoxHeight) / test.frame_height;
  double width_scale = std::min(scale_x, scale_y);
  double height_scale = width_scale;
  if (test.fit == VideoFit::kCover) {
    width_scale = std::max(scale_x, scale_y);
    height_scale = width_scale;
  } else if (test.fit == VideoFit::kStretch) {
    width_scale = scale_x;
    height_scale = scale_y;
  }
  const double picture_width = test.frame_width * width_scale;
  const double picture_height = test.frame_height * height_scale;
  const double left = (kBoxWidth - picture_width) / 2.0;
  const double top = (kBoxHeight - picture_height) / 2.0;
  constexpr double kMargin = 4.0;

  int checked = 0;
  for (int32_t y = 2; y < kBoxHeight; y += 7) {
    for (int32_t x = 2; x < kBoxWidth; x += 7) {
      const double u = (x + 0.5 - left) / picture_width;
      const double v = (y + 0.5 - top) / picture_height;
      const bool near_edge =
          std::abs(x + 0.5 - left) < kMargin ||
          std::abs(x + 0.5 - (left + picture_width)) < kMargin ||
          std::abs(y + 0.5 - top) < kMargin ||
          std::abs(y + 0.5 - (top + picture_height)) < kMargin ||
          std::abs(u - 0.5) * picture_width < kMargin ||
          std::abs(v - 0.5) * picture_height < kMargin;
      if (near_edge) {
        continue;
      }
      testing::Rgb expected{.red = 0.0, .green = 0.0, .blue = 0.0};
      if (u >= 0.0 && u < 1.0 && v >= 0.0 && v < 1.0) {
        expected =
            testing::ColourBars().at((static_cast<size_t>(v >= 0.5) * 2) +
                                     static_cast<size_t>(u >= 0.5));
      }
      const Pixel actual = PixelAt(image, x, y);
      EXPECT_NEAR(actual.red, expected.red * 255.0, kColourBarTolerance)
          << x << "," << y;
      EXPECT_NEAR(actual.green, expected.green * 255.0, kColourBarTolerance)
          << x << "," << y;
      EXPECT_NEAR(actual.blue, expected.blue * 255.0, kColourBarTolerance)
          << x << "," << y;
      ++checked;
    }
  }
  EXPECT_GT(checked, 400);
  ASSERT_EQ(observer->records.size(), 1U);
  const PixelRect visible = observer->records.front().video_rect;
  const bool contain = test.fit == VideoFit::kContain;
  EXPECT_NEAR(visible.x, contain ? left : 0.0, 1.0);
  EXPECT_NEAR(visible.y, contain ? top : 0.0, 1.0);
  EXPECT_NEAR(visible.x + visible.width,
              contain ? left + picture_width : kBoxWidth, 1.0);
  EXPECT_NEAR(visible.y + visible.height,
              contain ? top + picture_height : kBoxHeight, 1.0);
}

INSTANTIATE_TEST_SUITE_P(
    FourToThreeAndTwentyOneToNineInSixteenToNine, FitGoldenTest,
    ::testing::Combine(::testing::ValuesIn(AvailableBackends()),
                       ::testing::Values(FitCase{VideoFit::kContain, 160, 120},
                                         FitCase{VideoFit::kCover, 160, 120},
                                         FitCase{VideoFit::kStretch, 160, 120},
                                         FitCase{VideoFit::kContain, 224, 96},
                                         FitCase{VideoFit::kCover, 224, 96},
                                         FitCase{VideoFit::kStretch, 224, 96})),
    BackendTupleName<FitCase>);

struct FillCase {
  VideoColour colour;
  VideoFit fit;
};

class FillGoldenTest
    : public ::testing::TestWithParam<std::tuple<PresenterBackend, FillCase>> {
};

TEST_P(FillGoldenTest, TheLetterboxIsTheFillColour) {
  const PresenterBackend backend = std::get<0>(GetParam());
  const FillCase& test = std::get<1>(GetParam());
  constexpr int32_t kBoxWidth = 320;
  constexpr int32_t kBoxHeight = 180;
  auto presenter = CreateSized(backend, testing::Size(kBoxWidth, kBoxHeight));
  if (presenter == nullptr) {
    GTEST_SKIP() << "The presenter is unavailable";
  }
  const TestFrame frame = MakeQuadrantFrame(160, 120);
  PresentRequest request;
  request.frame = &frame.Frame();
  request.fit = test.fit;
  request.fill = {.mode = VideoFillMode::kSolid, .colour = test.colour};
  ASSERT_TRUE(presenter->Get().Present(request).ok());
  const absl::StatusOr<RgbaImage> read = presenter->ReadbackTarget();
  ASSERT_TRUE(read.ok());
  const RgbaImage& image = *read;
  ASSERT_EQ(image.size, (testing::Size(kBoxWidth, kBoxHeight)));

  const std::vector<std::pair<int32_t, int32_t>> pillars = {
      {2, 2}, {2, 90}, {2, 177}, {37, 90}, {282, 90}, {317, 2}, {317, 177}};
  for (const auto& [x, y] : pillars) {
    const Pixel actual = PixelAt(image, x, y);
    if (test.fit == VideoFit::kContain) {
      EXPECT_EQ(actual.red, test.colour.red) << x << "," << y;
      EXPECT_EQ(actual.green, test.colour.green) << x << "," << y;
      EXPECT_EQ(actual.blue, test.colour.blue) << x << "," << y;
    } else {
      EXPECT_NE((std::array<int, 3>{actual.red, actual.green, actual.blue}),
                (std::array<int, 3>{test.colour.red, test.colour.green,
                                    test.colour.blue}))
          << "the picture covers the box at " << x << "," << y;
    }
  }
}

INSTANTIATE_TEST_SUITE_P(
    SolidFillInSixteenToNine, FillGoldenTest,
    ::testing::Combine(
        ::testing::ValuesIn(AvailableBackends()),
        ::testing::Values(
            FillCase{VideoColour{.red = 0, .green = 0, .blue = 0, .alpha = 255},
                     VideoFit::kContain},
            FillCase{
                VideoColour{.red = 0, .green = 128, .blue = 128, .alpha = 255},
                VideoFit::kContain},
            FillCase{
                VideoColour{.red = 255, .green = 64, .blue = 0, .alpha = 255},
                VideoFit::kContain},
            FillCase{
                VideoColour{.red = 255, .green = 64, .blue = 0, .alpha = 255},
                VideoFit::kCover})),
    BackendTupleName<FillCase>);

TEST_P(VideoGoldenTest, TheRecordedVideoRectangleIsTheVisiblePartForEveryFit) {
  auto presenter = CreateSized(testing::Size(320, 180));
  if (presenter == nullptr) {
    GTEST_SKIP() << "The presenter is unavailable";
  }
  const TestFrame frame = MakeQuadrantFrame(160, 120);
  auto observer = std::make_shared<RecordingObserver>();
  presenter->Get().SetObserver(observer);
  const auto visible_after = [&](VideoFit fit) {
    PresentRequest request;
    request.frame = &frame.Frame();
    request.fit = fit;
    EXPECT_TRUE(presenter->Get().Present(request).ok());
    return observer->records.back().video_rect;
  };
  EXPECT_EQ(visible_after(VideoFit::kContain),
            (testing::Rect(40, 0, 240, 180)));
  EXPECT_EQ(visible_after(VideoFit::kCover), (testing::Rect(0, 0, 320, 180)));
  EXPECT_EQ(visible_after(VideoFit::kStretch), (testing::Rect(0, 0, 320, 180)));
  EXPECT_EQ(visible_after(VideoFit::kContain),
            (testing::Rect(40, 0, 240, 180)));
}

TEST_P(VideoGoldenTest, ReportsCapabilitiesAndUnknownOffscreenRefreshRate) {
  auto presenter = CreateSized(testing::Size(32, 32));
  if (presenter == nullptr) {
    GTEST_SKIP() << "The presenter is unavailable";
  }
  const PresenterCapabilities capabilities = presenter->Get().Capabilities();
  EXPECT_TRUE(capabilities.offscreen);
  EXPECT_FALSE(capabilities.backend.empty());
  EXPECT_EQ(capabilities.present_timing, PresentTimingSupport::kNone);
  EXPECT_FALSE(capabilities.present_timing_fallback_reason.empty());
  EXPECT_EQ(capabilities.rate_match.status,
            DisplayRateMatchStatus::kUnknownContentRate);
  EXPECT_FALSE(presenter->Get().CurrentRefreshRate().is_known());
  EXPECT_TRUE(presenter->Get().CurrentRefreshRate().Interval().is_unknown());
}

TEST_P(VideoGoldenTest, TurningRateMatchingOffAndOnReplansAtOnce) {
  auto presenter = CreateSized(testing::Size(32, 32));
  if (presenter == nullptr) {
    GTEST_SKIP() << "The presenter is unavailable";
  }
  presenter->Get().SetDisplayRateMatch(DisplayRateMatch::kOff);
  EXPECT_EQ(presenter->Get().Capabilities().rate_match.status,
            DisplayRateMatchStatus::kOff);
  presenter->Get().SetContentFrameRate(Rational::Of(24, 1));
  const DisplayRateMatchPlan off = presenter->Get().Capabilities().rate_match;
  EXPECT_EQ(off.status, DisplayRateMatchStatus::kOff);
  EXPECT_FALSE(off.requested_rate.has_value());
  presenter->Get().SetDisplayRateMatch(DisplayRateMatch::kSeamless);
  const DisplayRateMatchPlan on = presenter->Get().Capabilities().rate_match;
  EXPECT_NE(on.status, DisplayRateMatchStatus::kOff);
  EXPECT_NE(on.status, DisplayRateMatchStatus::kUnknownContentRate);
}

TEST_F(SdlGpuTest, RejectsInvalidFramesInFlight) {
  GpuPresenterOptions options;
  options.frames_in_flight = 4;
  EXPECT_FALSE(GpuPresenter::Create(options).ok());
}

struct TurnCase {
  VideoRotation rotation;
  PixelRect picture;
  std::array<size_t, 4> corners;
};

class RotationGoldenTest
    : public ::testing::TestWithParam<std::tuple<PresenterBackend, TurnCase>> {
};

TEST_P(RotationGoldenTest, DrawsEachSourceCornerWhereTheRotationPutsIt) {
  const TurnCase& test = std::get<1>(GetParam());
  auto presenter =
      CreateSized(std::get<0>(GetParam()), testing::Size(320, 320));
  if (presenter == nullptr) {
    GTEST_SKIP() << "The presenter is unavailable";
  }
  const TestFrame frame = MakeQuadrantFrame(160, 80);
  auto observer = std::make_shared<RecordingObserver>();
  presenter->Get().SetObserver(observer);
  PresentRequest request;
  request.frame = &frame.Frame();
  request.rotation = test.rotation;
  ASSERT_TRUE(presenter->Get().Present(request).ok());
  ASSERT_FALSE(observer->records.empty());
  EXPECT_EQ(observer->records.back().video_rect, test.picture);
  const absl::StatusOr<RgbaImage> image = presenter->ReadbackTarget();
  ASSERT_TRUE(image.ok()) << image.status();
  for (size_t corner = 0; corner < test.corners.size(); ++corner) {
    const int32_t column = corner % 2 == 0 ? 1 : 3;
    const int32_t row = corner < 2 ? 1 : 3;
    const Pixel actual =
        PixelAt(*image, test.picture.x + ((test.picture.width * column) / 4),
                test.picture.y + ((test.picture.height * row) / 4));
    const testing::Rgb& expected =
        testing::ColourBars().at(test.corners.at(corner));
    EXPECT_NEAR(actual.red, expected.red * 255.0, 4.0) << corner;
    EXPECT_NEAR(actual.green, expected.green * 255.0, 4.0) << corner;
    EXPECT_NEAR(actual.blue, expected.blue * 255.0, 4.0) << corner;
  }
  const bool tall = test.picture.width < test.picture.height;
  const Pixel outside =
      tall ? PixelAt(*image, 40, 160) : PixelAt(*image, 160, 40);
  EXPECT_EQ(outside.red, 0);
  EXPECT_EQ(outside.green, 0);
  EXPECT_EQ(outside.blue, 0);
}

INSTANTIATE_TEST_SUITE_P(
    QuarterTurns, RotationGoldenTest,
    ::testing::Combine(
        ::testing::ValuesIn(AvailableBackends()),
        ::testing::Values(TurnCase{.rotation = VideoRotation::kNone,
                                   .picture = testing::Rect(0, 80, 320, 160),
                                   .corners = {0, 1, 2, 3}},
                          TurnCase{.rotation = VideoRotation::k90,
                                   .picture = testing::Rect(80, 0, 160, 320),
                                   .corners = {2, 0, 3, 1}},
                          TurnCase{.rotation = VideoRotation::k180,
                                   .picture = testing::Rect(0, 80, 320, 160),
                                   .corners = {3, 2, 1, 0}},
                          TurnCase{.rotation = VideoRotation::k270,
                                   .picture = testing::Rect(80, 0, 160, 320),
                                   .corners = {1, 3, 0, 2}})),
    BackendTupleName<TurnCase>);

TEST_P(VideoGoldenTest, ARotatedAnamorphicClipTurnsItsDisplayAspect) {
  auto presenter = CreateSized(testing::Size(800, 480));
  if (presenter == nullptr) {
    GTEST_SKIP() << "The presenter is unavailable";
  }
  ColorSpace color;
  color.matrix = 6;
  const TestFrame frame = MakeColourBarFrame(PixelFormat::kI420, 720, 480,
                                             color, MatrixStandard::kBt601);
  auto observer = std::make_shared<RecordingObserver>();
  presenter->Get().SetObserver(observer);
  const auto placed = [&](VideoRotation rotation, VideoFit fit) {
    PresentRequest request;
    request.frame = &frame.Frame();
    request.sample_aspect_ratio = Rational::Of(8, 9);
    request.rotation = rotation;
    request.fit = fit;
    EXPECT_TRUE(presenter->Get().Present(request).ok());
    return observer->records.back().video_rect;
  };
  EXPECT_EQ(placed(VideoRotation::kNone, VideoFit::kContain),
            (testing::Rect(80, 0, 640, 480)));
  EXPECT_EQ(placed(VideoRotation::k90, VideoFit::kContain),
            (testing::Rect(220, 0, 360, 480)));
  EXPECT_EQ(placed(VideoRotation::k270, VideoFit::kContain),
            (testing::Rect(220, 0, 360, 480)));
  EXPECT_EQ(placed(VideoRotation::k180, VideoFit::kContain),
            (testing::Rect(80, 0, 640, 480)));
  EXPECT_EQ(placed(VideoRotation::k90, VideoFit::kCover),
            (testing::Rect(0, 0, 800, 480)));
  const absl::StatusOr<RgbaImage> covered = presenter->ReadbackTarget();
  ASSERT_TRUE(covered.ok()) << covered.status();
  EXPECT_GT(PixelAt(*covered, 4, 200).green, 200);
  EXPECT_GT(PixelAt(*covered, 795, 200).green, 200);
}

constexpr int kToneMapTolerance = 3;
constexpr uint8_t kBt2020Code = 9;
constexpr uint8_t kPqCode = 16;
constexpr uint8_t kHlgCode = 18;
constexpr LinearRgb kDisplayP3Red = {1.0931, -0.2266, -0.1504};

struct ToneMapCase {
  uint8_t transfer;
  ToneMappingAlgorithm algorithm;
  std::array<testing::Rgb, 8> bars;
};

TestFrame MakeHdrBarFrame(uint8_t transfer,
                          const std::array<testing::Rgb, 8>& bars) {
  ColorSpace color;
  color.primaries = kBt2020Code;
  color.matrix = kBt2020Code;
  color.transfer = transfer;
  TestFrame frame(PixelFormat::kP010, 128, 32, color);
  for (int32_t y = 0; y < 32; ++y) {
    for (int32_t x = 0; x < 128; ++x) {
      const testing::Yuv yuv = testing::Encode(
          bars.at(static_cast<size_t>(x / 16)), MatrixStandard::kBt2020);
      frame.SetLuma(x, y, testing::Quantize(yuv.luma, 10, false, false));
    }
  }
  for (int32_t y = 0; y < 16; ++y) {
    for (int32_t x = 0; x < 64; ++x) {
      const testing::Yuv yuv = testing::Encode(
          bars.at(static_cast<size_t>(x / 8)), MatrixStandard::kBt2020);
      frame.SetChroma(x, y,
                      testing::Quantize(yuv.blue_difference, 10, true, false),
                      testing::Quantize(yuv.red_difference, 10, true, false));
    }
  }
  return frame;
}

LinearRgb DecodedSignal(const TestFrame& frame, int32_t x, int32_t y) {
  const LumaWeights weights = WeightsOf(MatrixStandard::kBt2020);
  const double green_weight = 1.0 - weights.red - weights.blue;
  const double luma = DecodeComponent(frame.LumaCode(x, y), 10, false, false);
  const std::array<uint16_t, 2> chroma = frame.ChromaCodes(x / 2, y / 2);
  const double blue = DecodeComponent(chroma.at(0), 10, false, true);
  const double red = DecodeComponent(chroma.at(1), 10, false, true);
  const double r = luma + (2.0 * (1.0 - weights.red) * red);
  const double b = luma + (2.0 * (1.0 - weights.blue) * blue);
  const double g =
      (luma - (weights.red * r) - (weights.blue * b)) / green_weight;
  return {std::clamp(r, 0.0, 1.0), std::clamp(g, 0.0, 1.0),
          std::clamp(b, 0.0, 1.0)};
}

class ToneMapGoldenTest : public GpuTest,
                          public ::testing::WithParamInterface<ToneMapCase> {};

TEST_P(ToneMapGoldenTest, HdrBarsMatchTheCpuToneMapReference) {
  const ToneMapCase& test = GetParam();
  GpuPresenterOptions options;
  options.offscreen_logical_size = testing::Size(128, 32);
  auto presenter = CreatePresenter(options);
  if (presenter == nullptr) {
    GTEST_SKIP() << "The presenter is unavailable";
  }
  const TestFrame frame = MakeHdrBarFrame(test.transfer, test.bars);
  PresentRequest request;
  request.frame = &frame.Frame();
  request.tone_mapping = test.algorithm;
  ASSERT_TRUE(presenter->Present(request).ok());
  const absl::StatusOr<RgbaImage> image = presenter->ReadbackTarget();
  ASSERT_TRUE(image.ok()) << image.status();
  const HdrTransfer transfer = ClassifyTransfer(test.transfer);
  const LuminanceRange source = SourceRange(transfer, {});
  for (int32_t bar = 0; bar < 8; ++bar) {
    const int32_t x = (bar * 16) + 8;
    const LinearRgb expected =
        ToneMapToSdr(DecodedSignal(frame, x, 16), transfer, source,
                     test.algorithm, kReferenceWhiteNits);
    const Pixel actual = PixelAt(*image, x, 16);
    EXPECT_NEAR(actual.red, EncodeBt1886(expected.at(0)) * 255.0,
                kToneMapTolerance)
        << bar;
    EXPECT_NEAR(actual.green, EncodeBt1886(expected.at(1)) * 255.0,
                kToneMapTolerance)
        << bar;
    EXPECT_NEAR(actual.blue, EncodeBt1886(expected.at(2)) * 255.0,
                kToneMapTolerance)
        << bar;
  }
}

std::array<testing::Rgb, 8> PqBars() {
  const auto grey = [](double nits) {
    const double signal = NitsToPq(nits);
    return testing::Rgb{.red = signal, .green = signal, .blue = signal};
  };
  const double bright = NitsToPq(1000.0);
  return {grey(100.0),
          grey(kReferenceWhiteNits),
          grey(600.0),
          grey(4000.0),
          testing::Rgb{.red = bright, .green = 0.0, .blue = 0.0},
          testing::Rgb{.red = 0.0, .green = bright, .blue = 0.0},
          testing::Rgb{.red = 0.0, .green = 0.0, .blue = bright},
          testing::Rgb{.red = 0.7, .green = 0.6, .blue = 0.4}};
}

std::array<testing::Rgb, 8> HlgBars() {
  return {testing::Rgb{.red = 0.25, .green = 0.25, .blue = 0.25},
          testing::Rgb{.red = 0.5, .green = 0.5, .blue = 0.5},
          testing::Rgb{.red = 0.75, .green = 0.75, .blue = 0.75},
          testing::Rgb{.red = 1.0, .green = 1.0, .blue = 1.0},
          testing::Rgb{.red = 0.75, .green = 0.0, .blue = 0.0},
          testing::Rgb{.red = 0.0, .green = 0.75, .blue = 0.0},
          testing::Rgb{.red = 0.0, .green = 0.0, .blue = 0.75},
          testing::Rgb{.red = 0.8, .green = 0.6, .blue = 0.3}};
}

INSTANTIATE_TEST_SUITE_P(
    PqAndHlg, ToneMapGoldenTest,
    ::testing::Values(
        ToneMapCase{kPqCode, ToneMappingAlgorithm::kBt2390, PqBars()},
        ToneMapCase{kPqCode, ToneMappingAlgorithm::kClip, PqBars()},
        ToneMapCase{kHlgCode, ToneMappingAlgorithm::kBt2390, HlgBars()}));

TEST_F(SdlGpuTest, ContentLightLevelChangesTheToneMap) {
  auto presenter = CreateSized(testing::Size(128, 32));
  if (presenter == nullptr) {
    GTEST_SKIP() << "The presenter is unavailable";
  }
  std::array<testing::Rgb, 8> bars{};
  const double signal = NitsToPq(800.0);
  bars.fill(testing::Rgb{.red = signal, .green = signal, .blue = signal});
  const TestFrame frame = MakeHdrBarFrame(kPqCode, bars);
  const auto render = [&](const HdrStaticMetadata& metadata) {
    PresentRequest request;
    request.frame = &frame.Frame();
    request.hdr_static_metadata = metadata;
    EXPECT_TRUE(presenter->Present(request).ok());
    const absl::StatusOr<RgbaImage> image = presenter->ReadbackTarget();
    EXPECT_TRUE(image.ok());
    return image.ok() ? PixelAt(*image, 64, 16).green : -1;
  };
  HdrStaticMetadata bright;
  bright.max_content_light_level = 4000;
  const int default_peak = render({});
  const int content_peak = render(bright);
  EXPECT_GT(default_peak, 0);
  EXPECT_LT(content_peak, default_peak);
}

TEST_F(SdlGpuTest, ARepeatedFrameKeepsTheMetadataItWasPresentedWith) {
  auto presenter = CreateSized(testing::Size(128, 32));
  if (presenter == nullptr) {
    GTEST_SKIP() << "The presenter is unavailable";
  }
  std::array<testing::Rgb, 8> bars{};
  const double signal = NitsToPq(800.0);
  bars.fill(testing::Rgb{.red = signal, .green = signal, .blue = signal});
  const TestFrame frame = MakeHdrBarFrame(kPqCode, bars);
  const auto read = [&] {
    const absl::StatusOr<RgbaImage> image = presenter->ReadbackTarget();
    EXPECT_TRUE(image.ok());
    return image.ok() ? PixelAt(*image, 64, 16).green : -1;
  };
  HdrStaticMetadata bright;
  bright.max_content_light_level = 4000;
  PresentRequest first;
  first.frame = &frame.Frame();
  first.hdr_static_metadata = bright;
  ASSERT_TRUE(presenter->Present(first).ok());
  const int presented = read();
  PresentRequest repeat;
  repeat.hdr_static_metadata = {};
  ASSERT_TRUE(presenter->Present(repeat).ok());
  EXPECT_EQ(read(), presented);
}

TEST_F(SdlGpuTest, SdrFramesKeepTheSdrConversion) {
  auto presenter = CreateSized(testing::Size(128, 32));
  if (presenter == nullptr) {
    GTEST_SKIP() << "The presenter is unavailable";
  }
  std::array<testing::Rgb, 8> bars{};
  bars.fill(testing::Rgb{.red = 0.5, .green = 0.5, .blue = 0.5});
  const TestFrame frame = MakeHdrBarFrame(1, bars);
  PresentRequest request;
  request.frame = &frame.Frame();
  ASSERT_TRUE(presenter->Present(request).ok());
  const absl::StatusOr<RgbaImage> image = presenter->ReadbackTarget();
  ASSERT_TRUE(image.ok()) << image.status();
  EXPECT_NEAR(PixelAt(*image, 64, 16).green, 0.5 * 255.0, kColourBarTolerance);
}

struct Hdr10Case {
  uint8_t transfer;
  std::array<testing::Rgb, 8> bars;
};

class Hdr10GoldenTest : public GpuTest,
                        public ::testing::WithParamInterface<Hdr10Case> {};

TEST_P(Hdr10GoldenTest, HdrBarsMatchTheCpuHdr10Reference) {
  const Hdr10Case& test = GetParam();
  GpuPresenterOptions options;
  options.offscreen_logical_size = testing::Size(128, 32);
  options.offscreen_hdr10 = true;
  auto presenter = CreatePresenter(options);
  if (presenter == nullptr) {
    GTEST_SKIP() << "The presenter is unavailable";
  }
  if (!presenter->Capabilities().hdr10_output) {
    GTEST_SKIP() << "The device cannot render to a 10-bit target";
  }
  const TestFrame frame = MakeHdrBarFrame(test.transfer, test.bars);
  PresentRequest request;
  request.frame = &frame.Frame();
  ASSERT_TRUE(presenter->Present(request).ok());
  const absl::StatusOr<RgbaImage> image = presenter->ReadbackTarget();
  ASSERT_TRUE(image.ok()) << image.status();
  const HdrTransfer transfer = ClassifyTransfer(test.transfer);
  for (int32_t bar = 0; bar < 8; ++bar) {
    const int32_t x = (bar * 16) + 8;
    const LinearRgb expected =
        EncodeHdr10(DecodedSignal(frame, x, 16), transfer);
    const Pixel actual = PixelAt(*image, x, 16);
    EXPECT_NEAR(actual.red, expected.at(0) * 255.0, kToneMapTolerance) << bar;
    EXPECT_NEAR(actual.green, expected.at(1) * 255.0, kToneMapTolerance) << bar;
    EXPECT_NEAR(actual.blue, expected.at(2) * 255.0, kToneMapTolerance) << bar;
  }
}

INSTANTIATE_TEST_SUITE_P(PqAndHlg, Hdr10GoldenTest,
                         ::testing::Values(Hdr10Case{kPqCode, PqBars()},
                                           Hdr10Case{kHlgCode, HlgBars()}));

class Hdr10Test : public GpuTest {
 protected:
  static std::unique_ptr<GpuPresenter> CreateHdr10() {
    GpuPresenterOptions options;
    options.offscreen_logical_size = testing::Size(128, 32);
    options.offscreen_hdr10 = true;
    auto presenter = CreatePresenter(options);
    if (presenter != nullptr && !presenter->Capabilities().hdr10_output) {
      return nullptr;
    }
    return presenter;
  }
};

TEST_F(Hdr10Test, TheSdrModeToneMapsOnAnHdr10Display) {
  auto presenter = CreateHdr10();
  if (presenter == nullptr) {
    GTEST_SKIP() << "No 10-bit target";
  }
  const TestFrame frame = MakeHdrBarFrame(kPqCode, PqBars());
  PresentRequest request;
  request.frame = &frame.Frame();
  request.hdr_output = HdrOutputMode::kSdr;
  ASSERT_TRUE(presenter->Present(request).ok());
  const absl::StatusOr<RgbaImage> image = presenter->ReadbackTarget();
  ASSERT_TRUE(image.ok()) << image.status();
  const LinearRgb expected =
      ToneMapToSdr(DecodedSignal(frame, 56, 16), HdrTransfer::kPq,
                   SourceRange(HdrTransfer::kPq, {}),
                   ToneMappingAlgorithm::kBt2390, kReferenceWhiteNits);
  EXPECT_NEAR(PixelAt(*image, 56, 16).green,
              EncodeBt1886(expected.at(1)) * 255.0, kToneMapTolerance);
}

TEST_F(Hdr10Test, AnSdrFrameReturnsTheTargetToSdr) {
  auto presenter = CreateHdr10();
  if (presenter == nullptr) {
    GTEST_SKIP() << "No 10-bit target";
  }
  std::array<testing::Rgb, 8> bars{};
  bars.fill(testing::Rgb{.red = 1.0, .green = 1.0, .blue = 1.0});
  const TestFrame hdr = MakeHdrBarFrame(kHlgCode, bars);
  PresentRequest request;
  request.frame = &hdr.Frame();
  ASSERT_TRUE(presenter->Present(request).ok());
  absl::StatusOr<RgbaImage> image = presenter->ReadbackTarget();
  ASSERT_TRUE(image.ok()) << image.status();
  EXPECT_NEAR(PixelAt(*image, 64, 16).green,
              NitsToPq(kHlgNominalPeakNits) * 255.0, kToneMapTolerance);
  bars.fill(testing::Rgb{.red = 0.5, .green = 0.5, .blue = 0.5});
  const TestFrame sdr = MakeHdrBarFrame(1, bars);
  request.frame = &sdr.Frame();
  ASSERT_TRUE(presenter->Present(request).ok());
  image = presenter->ReadbackTarget();
  ASSERT_TRUE(image.ok()) << image.status();
  EXPECT_NEAR(PixelAt(*image, 64, 16).green, 0.5 * 255.0, kColourBarTolerance);
}

TEST_P(Hdr10GoldenTest, TranslucentOverlaysBlendInLinearLight) {
  const Hdr10Case& test = GetParam();
  GpuPresenterOptions options;
  options.offscreen_logical_size = testing::Size(128, 32);
  options.offscreen_hdr10 = true;
  auto presenter = CreatePresenter(options);
  if (presenter == nullptr || !presenter->Capabilities().hdr10_output) {
    GTEST_SKIP() << "No HDR10 target with linear compositing";
  }
  constexpr float kAlpha = 0.5F;
  presenter->SetOverlaySource(std::make_shared<OverlayQuads>(kAlpha, true));
  const TestFrame frame = MakeHdrBarFrame(test.transfer, test.bars);
  PresentRequest request;
  request.frame = &frame.Frame();
  ASSERT_TRUE(presenter->Present(request).ok());
  request.frame = nullptr;

  const HdrTransfer transfer = ClassifyTransfer(test.transfer);
  const std::array<int32_t, 4> sample_positions = {8, 56, 72, 120};
  for (const int32_t height : {32, 40}) {
    SCOPED_TRACE(height);
    ASSERT_TRUE(
        presenter->ResizeOffscreen(testing::Size(128, height), 1.0F).ok());
    ASSERT_TRUE(presenter->Present(request).ok());
    const absl::StatusOr<RgbaImage> image = presenter->ReadbackTarget();
    ASSERT_TRUE(image.ok()) << image.status();
    for (const int32_t x : sample_positions) {
      const double overlay_srgb = x < 64 ? 1.0 : 0.5;
      const double overlay_nits =
          SrgbToLinear(overlay_srgb) * kReferenceWhiteNits;
      constexpr double kAtlasCoverage =
          static_cast<double>(OverlayQuads::kPartialCoverage) / 255.0;
      const double coverage = x < 64 ? 1.0 : kAtlasCoverage;
      const LinearRgb video =
          EncodeHdr10(DecodedSignal(frame, x, 16), transfer);
      const Pixel actual = PixelAt(*image, x, 16);
      const std::array<int, 3> channels = {actual.red, actual.green,
                                           actual.blue};
      for (size_t channel = 0; channel < channels.size(); ++channel) {
        const double nits = std::lerp(PqToNits(video.at(channel)), overlay_nits,
                                      static_cast<double>(kAlpha) * coverage);
        EXPECT_NEAR(channels.at(channel), NitsToPq(nits) * 255.0,
                    kToneMapTolerance)
            << x << ", channel " << channel;
      }
    }
  }
}

TEST_F(Hdr10Test, OverlaysLandAtReferenceWhite) {
  auto presenter = CreateHdr10();
  if (presenter == nullptr) {
    GTEST_SKIP() << "No 10-bit target";
  }
  presenter->SetOverlaySource(std::make_shared<OverlayQuads>());
  const TestFrame frame = MakeHdrBarFrame(kHlgCode, HlgBars());
  PresentRequest request;
  request.frame = &frame.Frame();
  ASSERT_TRUE(presenter->Present(request).ok());
  const absl::StatusOr<RgbaImage> image = presenter->ReadbackTarget();
  ASSERT_TRUE(image.ok()) << image.status();
  const LinearRgb white = UiColorToHdr10({1.0, 1.0, 1.0});
  const LinearRgb grey = UiColorToHdr10({0.5, 0.5, 0.5});
  EXPECT_NEAR(PixelAt(*image, 32, 16).green, white.at(1) * 255.0,
              kToneMapTolerance);
  EXPECT_NEAR(PixelAt(*image, 96, 16).green, grey.at(1) * 255.0,
              kToneMapTolerance);
}

TEST_F(SdlGpuTest, OverlaysKeepTheirSdrValuesOnAnSdrTarget) {
  auto presenter = CreateSized(testing::Size(128, 32));
  if (presenter == nullptr) {
    GTEST_SKIP() << "The presenter is unavailable";
  }
  presenter->SetOverlaySource(std::make_shared<OverlayQuads>());
  const TestFrame frame = MakeHdrBarFrame(kHlgCode, HlgBars());
  PresentRequest request;
  request.frame = &frame.Frame();
  ASSERT_TRUE(presenter->Present(request).ok());
  const absl::StatusOr<RgbaImage> image = presenter->ReadbackTarget();
  ASSERT_TRUE(image.ok()) << image.status();
  EXPECT_NEAR(PixelAt(*image, 32, 16).green, 255.0, kColourBarTolerance);
  EXPECT_NEAR(PixelAt(*image, 96, 16).green, 0.5 * 255.0, kColourBarTolerance);
}

struct ExtendedLinearCase {
  uint8_t transfer;
  std::array<testing::Rgb, 8> bars;
  float sdr_white_level;
  float hdr_headroom = 0.0F;
  ToneMappingAlgorithm algorithm = ToneMappingAlgorithm::kBt2390;
};

class ExtendedLinearTest : public GpuTest {
 protected:
  static constexpr double kRelativeTolerance = 0.01;
  static constexpr double kAbsoluteTolerance = 0.005;

  static std::unique_ptr<GpuPresenter> CreateExtendedLinear(
      float sdr_white_level, float hdr_headroom = 0.0F) {
    GpuPresenterOptions options;
    options.offscreen_logical_size = testing::Size(128, 32);
    options.offscreen_extended_linear = true;
    options.offscreen_sdr_white_level = sdr_white_level;
    options.offscreen_hdr_headroom = hdr_headroom;
    auto presenter = CreatePresenter(options);
    if (presenter != nullptr &&
        !presenter->Capabilities().extended_linear_output) {
      return nullptr;
    }
    return presenter;
  }

  static std::array<float, 4> LinearAt(const LinearRgbaImage& image, int32_t x,
                                       int32_t y) {
    const size_t offset =
        ((static_cast<size_t>(y) * static_cast<size_t>(image.size.width)) +
         static_cast<size_t>(x)) *
        4;
    return {image.pixels.at(offset), image.pixels.at(offset + 1),
            image.pixels.at(offset + 2), image.pixels.at(offset + 3)};
  }

  static void ExpectLinearNear(float actual, double expected,
                               const std::string& label) {
    EXPECT_NEAR(actual, expected,
                kAbsoluteTolerance + (std::abs(expected) * kRelativeTolerance))
        << label;
  }
};

class ExtendedLinearGoldenTest
    : public ExtendedLinearTest,
      public ::testing::WithParamInterface<ExtendedLinearCase> {};

TEST_P(ExtendedLinearGoldenTest, HdrBarsMatchTheCpuExtendedLinearReference) {
  const ExtendedLinearCase& test = GetParam();
  auto presenter =
      CreateExtendedLinear(test.sdr_white_level, test.hdr_headroom);
  if (presenter == nullptr) {
    GTEST_SKIP() << "The device cannot render to a half-float target";
  }
  const TestFrame frame = MakeHdrBarFrame(test.transfer, test.bars);
  PresentRequest request;
  request.frame = &frame.Frame();
  request.tone_mapping = test.algorithm;
  ASSERT_TRUE(presenter->Present(request).ok());
  const absl::StatusOr<LinearRgbaImage> image =
      presenter->ReadbackLinearTarget();
  ASSERT_TRUE(image.ok()) << image.status();
  const HdrTransfer transfer = ClassifyTransfer(test.transfer);
  for (int32_t bar = 0; bar < 8; ++bar) {
    const int32_t x = (bar * 16) + 8;
    const LinearRgb expected =
        EncodeExtendedLinear(DecodedSignal(frame, x, 16), transfer,
                             SourceRange(transfer, {}), test.algorithm,
                             {.sdr_white_level = test.sdr_white_level,
                              .hdr_headroom = test.hdr_headroom});
    const std::array<float, 4> actual = LinearAt(*image, x, 16);
    for (size_t channel = 0; channel < 3; ++channel) {
      ExpectLinearNear(
          actual.at(channel), expected.at(channel),
          "bar " + std::to_string(bar) + " channel " + std::to_string(channel));
    }
    EXPECT_FLOAT_EQ(actual.at(3), 1.0F) << bar;
  }
}

INSTANTIATE_TEST_SUITE_P(
    PqAndHlg, ExtendedLinearGoldenTest,
    ::testing::Values(ExtendedLinearCase{kPqCode, PqBars(), 1.0F},
                      ExtendedLinearCase{kPqCode, PqBars(), 2.5F},
                      ExtendedLinearCase{kHlgCode, HlgBars(), 1.0F},
                      ExtendedLinearCase{kHlgCode, HlgBars(), 2.5F},
                      ExtendedLinearCase{kPqCode, PqBars(), 1.0F, 2.0F},
                      ExtendedLinearCase{kPqCode, PqBars(), 2.5F, 2.0F,
                                         ToneMappingAlgorithm::kClip},
                      ExtendedLinearCase{kHlgCode, HlgBars(), 1.0F, 1.5F},
                      ExtendedLinearCase{kHlgCode, HlgBars(), 2.5F, 4.0F}));

TEST_F(ExtendedLinearTest, HighlightsStayUnderTheHeadroomPeak) {
  constexpr float kWhite = 2.5F;
  constexpr float kHeadroom = 2.0F;
  auto presenter = CreateExtendedLinear(kWhite, kHeadroom);
  if (presenter == nullptr) {
    GTEST_SKIP() << "The device cannot render to a half-float target";
  }
  const TestFrame frame = MakeHdrBarFrame(kPqCode, PqBars());
  PresentRequest request;
  request.frame = &frame.Frame();
  ASSERT_TRUE(presenter->Present(request).ok());
  const absl::StatusOr<LinearRgbaImage> image =
      presenter->ReadbackLinearTarget();
  ASSERT_TRUE(image.ok()) << image.status();
  for (int32_t bar = 0; bar < 8; ++bar) {
    const std::array<float, 4> pixel = LinearAt(*image, (bar * 16) + 8, 16);
    for (size_t channel = 0; channel < 3; ++channel) {
      EXPECT_LE(pixel.at(channel), (kWhite * kHeadroom) + 0.02F)
          << bar << " " << channel;
    }
  }
  const std::array<float, 4> reference = LinearAt(*image, 24, 16);
  ExpectLinearNear(reference.at(1), kWhite, "reference white");
}

TEST_F(ExtendedLinearTest, ContentLightLevelChangesTheHeadroomCurve) {
  auto presenter = CreateExtendedLinear(1.0F, 3.0F);
  if (presenter == nullptr) {
    GTEST_SKIP() << "The device cannot render to a half-float target";
  }
  std::array<testing::Rgb, 8> bars{};
  const double signal = NitsToPq(500.0);
  bars.fill(testing::Rgb{.red = signal, .green = signal, .blue = signal});
  const TestFrame frame = MakeHdrBarFrame(kPqCode, bars);
  const auto render = [&](const HdrStaticMetadata& metadata) {
    PresentRequest request;
    request.frame = &frame.Frame();
    request.hdr_static_metadata = metadata;
    EXPECT_TRUE(presenter->Present(request).ok());
    const absl::StatusOr<LinearRgbaImage> image =
        presenter->ReadbackLinearTarget();
    EXPECT_TRUE(image.ok());
    return image.ok() ? LinearAt(*image, 64, 16).at(1) : -1.0F;
  };
  HdrStaticMetadata bright;
  bright.max_content_light_level = 4000;
  const float default_peak = render({});
  const float content_peak = render(bright);
  EXPECT_GT(default_peak, 0.0F);
  EXPECT_LT(content_peak, default_peak);
}

TEST_F(ExtendedLinearTest, Hdr10IsPreferredWhenBothAreAvailable) {
  GpuPresenterOptions options;
  options.offscreen_logical_size = testing::Size(128, 32);
  options.offscreen_hdr10 = true;
  options.offscreen_extended_linear = true;
  auto presenter = CreatePresenter(options);
  if (presenter == nullptr || !presenter->Capabilities().hdr10_output) {
    GTEST_SKIP() << "No 10-bit target";
  }
  const TestFrame frame = MakeHdrBarFrame(kPqCode, PqBars());
  PresentRequest request;
  request.frame = &frame.Frame();
  ASSERT_TRUE(presenter->Present(request).ok());
  EXPECT_EQ(presenter->ReadbackLinearTarget().status().code(),
            absl::StatusCode::kFailedPrecondition);
  const absl::StatusOr<RgbaImage> image = presenter->ReadbackTarget();
  ASSERT_TRUE(image.ok()) << image.status();
  const LinearRgb expected =
      EncodeHdr10(DecodedSignal(frame, 56, 16), HdrTransfer::kPq);
  EXPECT_NEAR(PixelAt(*image, 56, 16).green, expected.at(1) * 255.0,
              kToneMapTolerance);
}

TEST_F(ExtendedLinearTest, TheSdrModeToneMapsOnAnExtendedLinearDisplay) {
  auto presenter = CreateExtendedLinear(1.0F);
  if (presenter == nullptr) {
    GTEST_SKIP() << "No half-float target";
  }
  const TestFrame frame = MakeHdrBarFrame(kPqCode, PqBars());
  PresentRequest request;
  request.frame = &frame.Frame();
  request.hdr_output = HdrOutputMode::kSdr;
  ASSERT_TRUE(presenter->Present(request).ok());
  EXPECT_EQ(presenter->ReadbackLinearTarget().status().code(),
            absl::StatusCode::kFailedPrecondition);
  const absl::StatusOr<RgbaImage> image = presenter->ReadbackTarget();
  ASSERT_TRUE(image.ok()) << image.status();
  const LinearRgb expected =
      ToneMapToSdr(DecodedSignal(frame, 56, 16), HdrTransfer::kPq,
                   SourceRange(HdrTransfer::kPq, {}),
                   ToneMappingAlgorithm::kBt2390, kReferenceWhiteNits);
  EXPECT_NEAR(PixelAt(*image, 56, 16).green,
              EncodeBt1886(expected.at(1)) * 255.0, kToneMapTolerance);
}

TEST_F(ExtendedLinearTest, OverlaysLandAtTheSdrWhiteLevel) {
  auto presenter = CreateExtendedLinear(2.5F);
  if (presenter == nullptr) {
    GTEST_SKIP() << "No half-float target";
  }
  presenter->SetOverlaySource(std::make_shared<OverlayQuads>());
  const TestFrame frame = MakeHdrBarFrame(kHlgCode, HlgBars());
  PresentRequest request;
  request.frame = &frame.Frame();
  ASSERT_TRUE(presenter->Present(request).ok());
  const absl::StatusOr<LinearRgbaImage> image =
      presenter->ReadbackLinearTarget();
  ASSERT_TRUE(image.ok()) << image.status();
  const LinearRgb white = UiColorToExtendedLinear({1.0, 1.0, 1.0}, 2.5);
  const LinearRgb grey = UiColorToExtendedLinear({0.5, 0.5, 0.5}, 2.5);
  ExpectLinearNear(LinearAt(*image, 32, 16).at(1), white.at(1), "white");
  ExpectLinearNear(LinearAt(*image, 96, 16).at(1), grey.at(1), "grey");
}

TEST_F(ExtendedLinearTest, OverlayColoursOutsideSrgbKeepTheirSign) {
  GpuPresenterOptions options;
  options.offscreen_logical_size = testing::Size(128, 32);
  options.offscreen_extended_linear = true;
  options.offscreen_sdr_white_level = 2.5F;
  options.offscreen_display_gamut = OverlayGamut::kDisplayP3;
  auto presenter = CreatePresenter(options);
  if (presenter == nullptr ||
      !presenter->Capabilities().extended_linear_output) {
    GTEST_SKIP() << "No half-float target";
  }
  const LinearRgb wide = kDisplayP3Red;
  auto overlay = std::make_shared<OverlayQuads>(1.0F, false, wide);
  presenter->SetOverlaySource(overlay);
  const TestFrame frame = MakeHdrBarFrame(kHlgCode, HlgBars());
  PresentRequest request;
  request.frame = &frame.Frame();
  ASSERT_TRUE(presenter->Present(request).ok());
  EXPECT_EQ(overlay->last_target.gamut, OverlayGamut::kDisplayP3);
  EXPECT_EQ(presenter->Capabilities().overlay_gamut, OverlayGamut::kDisplayP3);
  const absl::StatusOr<LinearRgbaImage> image =
      presenter->ReadbackLinearTarget();
  ASSERT_TRUE(image.ok()) << image.status();
  const LinearRgb expected = UiColorToExtendedLinear(wide, 2.5);
  EXPECT_LT(expected.at(1), 0.0);
  for (size_t channel = 0; channel < 3; ++channel) {
    ExpectLinearNear(LinearAt(*image, 32, 16).at(channel), expected.at(channel),
                     "channel " + std::to_string(channel));
  }
}

TEST_F(ExtendedLinearTest, AnSdrTargetOffersOnlySrgbToTheOverlay) {
  GpuPresenterOptions options;
  options.offscreen_logical_size = testing::Size(128, 32);
  options.offscreen_extended_linear = true;
  options.offscreen_display_gamut = OverlayGamut::kDisplayP3;
  auto presenter = CreatePresenter(options);
  if (presenter == nullptr ||
      !presenter->Capabilities().extended_linear_output) {
    GTEST_SKIP() << "No half-float target";
  }
  auto overlay = std::make_shared<OverlayQuads>();
  presenter->SetOverlaySource(overlay);
  std::array<testing::Rgb, 8> bars{};
  bars.fill(testing::Rgb{.red = 0.5, .green = 0.5, .blue = 0.5});
  const TestFrame sdr = MakeHdrBarFrame(1, bars);
  PresentRequest request;
  request.frame = &sdr.Frame();
  ASSERT_TRUE(presenter->Present(request).ok());
  EXPECT_EQ(overlay->last_target.gamut, OverlayGamut::kSrgb);
  EXPECT_EQ(presenter->Capabilities().overlay_gamut, OverlayGamut::kSrgb);
  const TestFrame hdr = MakeHdrBarFrame(kHlgCode, HlgBars());
  request.frame = &hdr.Frame();
  ASSERT_TRUE(presenter->Present(request).ok());
  EXPECT_EQ(overlay->last_target.gamut, OverlayGamut::kDisplayP3);
  request.frame = &sdr.Frame();
  ASSERT_TRUE(presenter->Present(request).ok());
  EXPECT_EQ(overlay->last_target.gamut, OverlayGamut::kSrgb);
}

TEST_F(Hdr10Test, OverlayColoursOutsideSrgbReachTheWideContainer) {
  GpuPresenterOptions options;
  options.offscreen_logical_size = testing::Size(128, 32);
  options.offscreen_hdr10 = true;
  options.offscreen_display_gamut = OverlayGamut::kRec2020;
  auto presenter = CreatePresenter(options);
  if (presenter == nullptr || !presenter->Capabilities().hdr10_output) {
    GTEST_SKIP() << "No 10-bit target";
  }
  const LinearRgb wide = kDisplayP3Red;
  auto overlay = std::make_shared<OverlayQuads>(1.0F, false, wide);
  presenter->SetOverlaySource(overlay);
  const TestFrame frame = MakeHdrBarFrame(kHlgCode, HlgBars());
  PresentRequest request;
  request.frame = &frame.Frame();
  ASSERT_TRUE(presenter->Present(request).ok());
  EXPECT_EQ(overlay->last_target.gamut, OverlayGamut::kRec2020);
  const absl::StatusOr<RgbaImage> image = presenter->ReadbackTarget();
  ASSERT_TRUE(image.ok()) << image.status();
  const LinearRgb expected = UiColorToHdr10(wide);
  const LinearRgb clipped = UiColorToHdr10({1.0, 0.0, 0.0});
  EXPECT_GT(std::abs(expected.at(1) - clipped.at(1)) * 255.0,
            2.0 * kToneMapTolerance);
  EXPECT_NEAR(PixelAt(*image, 32, 16).red, expected.at(0) * 255.0,
              kToneMapTolerance);
  EXPECT_NEAR(PixelAt(*image, 32, 16).green, expected.at(1) * 255.0,
              kToneMapTolerance);
  EXPECT_NEAR(PixelAt(*image, 32, 16).blue, expected.at(2) * 255.0,
              kToneMapTolerance);
}

TEST_F(ExtendedLinearTest, EightBitReadbackClampsTheLinearValues) {
  auto presenter = CreateExtendedLinear(1.0F);
  if (presenter == nullptr) {
    GTEST_SKIP() << "No half-float target";
  }
  std::array<testing::Rgb, 8> bars{};
  const double signal = NitsToPq(1000.0);
  bars.fill(testing::Rgb{.red = signal, .green = signal, .blue = signal});
  const TestFrame frame = MakeHdrBarFrame(kPqCode, bars);
  PresentRequest request;
  request.frame = &frame.Frame();
  ASSERT_TRUE(presenter->Present(request).ok());
  const absl::StatusOr<RgbaImage> image = presenter->ReadbackTarget();
  ASSERT_TRUE(image.ok()) << image.status();
  EXPECT_EQ(PixelAt(*image, 64, 16).green, 255);
}

class ScriptedFrames final : public VideoFrameSource {
 public:
  explicit ScriptedFrames(std::vector<DecodedVideoFrame> frames)
      : frames_(std::move(frames)) {}

  std::optional<DecodedVideoFrame> TakeDueFrame(
      MediaTime time) noexcept override {
    static_cast<void>(time);
    ++request_count;
    if (next_ >= frames_.size() || (next_ % 2 == 1)) {
      ++next_;
      return std::nullopt;
    }
    return frames_[next_++];
  }

  size_t request_count = 0;

 private:
  std::vector<DecodedVideoFrame> frames_;
  size_t next_ = 0;
};

TEST_F(SdlGpuTest, VideoSinkPullsDueFramesAndReportsQuality) {
  auto presenter = CreateSized(testing::Size(64, 64));
  if (presenter == nullptr) {
    GTEST_SKIP() << "The presenter is unavailable";
  }
  ColorSpace color;
  color.matrix = 1;
  const TestFrame frame = MakeColourBarFrame(PixelFormat::kI420, 64, 64, color,
                                             MatrixStandard::kBt709);
  auto source = std::make_shared<ScriptedFrames>(
      std::vector<DecodedVideoFrame>(4, frame.Frame()));
  DesktopVideoSink sink(std::move(presenter));
  EXPECT_FALSE(sink.RunFrame(MediaTime::Zero()).ok());
  ASSERT_TRUE(sink.Start(source).ok());
  VideoInfo info;
  info.sample_aspect_ratio = Rational::Of(1, 1);
  sink.SetVideoInfo(info);
  ASSERT_TRUE(sink.SetBounds(OutputBounds{0, 0, 0, 0, 0}).ok());
  for (int index = 0; index < 4; ++index) {
    ASSERT_TRUE(sink.RunFrame(MediaTime::FromMilliseconds(
                                  static_cast<int64_t>(index) * 16))
                    .ok());
  }
  EXPECT_EQ(source->request_count, 4U);
  EXPECT_EQ(sink.PlaybackQuality().presented_frames, 2U);
  EXPECT_EQ(sink.PlaybackQuality().dropped_frames, 0U);
  ASSERT_TRUE(sink.Stop().ok());
  EXPECT_FALSE(sink.RunFrame(MediaTime::Zero()).ok());
}

TEST_P(VideoGoldenTest, RepeatedResizeAndPixelDensityChangesLeakNothing) {
  auto presenter = CreateSized(testing::Size(64, 64));
  if (presenter == nullptr) {
    GTEST_SKIP() << "The presenter is unavailable";
  }
  const std::function<int64_t()> live = presenter->LiveObjects();
  ColorSpace color;
  color.matrix = 1;
  const TestFrame frame = MakeColourBarFrame(PixelFormat::kI420, 64, 48, color,
                                             MatrixStandard::kBt709);
  PresentRequest request;
  request.frame = &frame.Frame();
  ASSERT_TRUE(presenter->Get().Present(request).ok());
  const int64_t baseline = live();
  const std::array<float, 4> densities = {1.0F, 1.5F, 2.0F, 3.0F};
  for (int index = 0; index < 200; ++index) {
    const PixelSize logical =
        testing::Size(32 + ((index * 7) % 160), 24 + ((index * 5) % 120));
    const float density =
        densities.at(static_cast<size_t>(index) % densities.size());
    ASSERT_TRUE(presenter->ResizeOffscreen(logical, density).ok());
    EXPECT_EQ(presenter->TargetPixels(), ScaleToPixels(logical, density));
    ASSERT_TRUE(presenter->Get().Present(request).ok());
    if (index % 25 == 0) {
      const absl::StatusOr<RgbaImage> image = presenter->ReadbackTarget();
      ASSERT_TRUE(image.ok());
      EXPECT_EQ(image->size, ScaleToPixels(logical, density));
    }
    EXPECT_EQ(live(), baseline);
  }
  presenter.reset();
  EXPECT_EQ(live(), 0);
}

TEST_P(VideoGoldenTest, ChangingFrameSizeAndFormatReplacesPlaneTextures) {
  auto presenter = CreateSized(testing::Size(64, 64));
  if (presenter == nullptr) {
    GTEST_SKIP() << "The presenter is unavailable";
  }
  const std::function<int64_t()> live = presenter->LiveObjects();
  ColorSpace color;
  color.matrix = 1;
  const std::array<std::pair<PixelFormat, int32_t>, 6> sequence = {{
      {PixelFormat::kI420, 64},
      {PixelFormat::kNv12, 48},
      {PixelFormat::kP010, 32},
      {PixelFormat::kI420, 64},
      {PixelFormat::kNv12, 48},
      {PixelFormat::kP010, 32},
  }};
  std::vector<int64_t> counts;
  for (const auto& [format, width] : sequence) {
    const TestFrame frame =
        MakeColourBarFrame(format, width, 16, color, MatrixStandard::kBt709);
    PresentRequest request;
    request.frame = &frame.Frame();
    ASSERT_TRUE(presenter->Get().Present(request).ok());
    counts.push_back(live());
  }
  EXPECT_EQ(counts[0], counts[3]);
  EXPECT_EQ(counts[1], counts[4]);
  EXPECT_EQ(counts[2], counts[5]);
  presenter.reset();
  EXPECT_EQ(live(), 0);
}

TEST_P(VideoGoldenTest, ARotatedHdrFrameIsToneMappedLikeTheUprightOne) {
  auto upright = CreateSized(testing::Size(128, 32));
  auto turned = CreateSized(testing::Size(32, 128));
  if (upright == nullptr || turned == nullptr) {
    GTEST_SKIP() << "The presenter is unavailable";
  }
  const TestFrame frame = MakeHdrBarFrame(kPqCode, PqBars());
  const RgbaImage flat = Render(*upright, frame);
  PresentRequest request;
  request.frame = &frame.Frame();
  request.rotation = VideoRotation::k90;
  ASSERT_TRUE(turned->Get().Present(request).ok());
  const absl::StatusOr<RgbaImage> image = turned->ReadbackTarget();
  ASSERT_TRUE(image.ok()) << image.status();
  for (int32_t bar = 0; bar < 8; ++bar) {
    const int32_t along = (bar * 16) + 8;
    const Pixel expected = PixelAt(flat, along, 16);
    const Pixel actual = PixelAt(*image, 16, along);
    EXPECT_NEAR(actual.red, expected.red, 2) << bar;
    EXPECT_NEAR(actual.green, expected.green, 2) << bar;
    EXPECT_NEAR(actual.blue, expected.blue, 2) << bar;
  }
  EXPECT_NE(PixelAt(*image, 16, 8).red, PixelAt(*image, 16, 72).red);
}

INSTANTIATE_TEST_SUITE_P(Backends, VideoGoldenTest,
                         ::testing::ValuesIn(AvailableBackends()),
                         BackendCaseName);

#ifdef __APPLE__

RgbaImage RenderImported(OffscreenPresenter& presenter, const TestFrame& frame,
                         bool full_range) {
  const DecodedVideoFrame imported =
      testing::MakeCoreVideoFrame(frame, full_range);
  EXPECT_NE(imported.storage, nullptr);
  PresentRequest request;
  request.frame = &imported;
  EXPECT_TRUE(presenter.Get().Present(request).ok());
  absl::StatusOr<RgbaImage> image = presenter.ReadbackTarget();
  EXPECT_TRUE(image.ok());
  return image.ok() ? *std::move(image) : RgbaImage{};
}

class CoreVideoColourBarTest : public ::testing::TestWithParam<BarCase> {};

TEST_P(CoreVideoColourBarTest, ImportedBuffersRenderReferenceRgb) {
  const BarCase& test = GetParam();
  auto presenter =
      CreateSized(PresenterBackend::kMetal, testing::Size(128, 32));
  if (presenter == nullptr) {
    GTEST_SKIP() << "The presenter is unavailable";
  }
  ColorSpace color;
  color.matrix = test.matrix_code;
  color.full_range = test.full_range;
  const TestFrame frame =
      MakeColourBarFrame(test.format, 128, 32, color, test.standard);
  const RgbaImage image = RenderImported(*presenter, frame, test.full_range);
  ASSERT_EQ(image.size, (testing::Size(128, 32)));
  for (size_t bar = 0; bar < testing::ColourBars().size(); ++bar) {
    const testing::Rgb& expected = testing::ColourBars().at(bar);
    const Pixel actual =
        PixelAt(image, (static_cast<int32_t>(bar) * 16) + 8, 16);
    EXPECT_NEAR(actual.red, expected.red * 255.0, kColourBarTolerance) << bar;
    EXPECT_NEAR(actual.green, expected.green * 255.0, kColourBarTolerance)
        << bar;
    EXPECT_NEAR(actual.blue, expected.blue * 255.0, kColourBarTolerance) << bar;
  }
  const RgbaImage cpu = Render(*presenter, frame);
  ExpectWithin(image, cpu, 0, 0.0);
}

INSTANTIATE_TEST_SUITE_P(
    Bt601AndBt709LimitedAndFull, CoreVideoColourBarTest,
    ::testing::Values(
        BarCase{PixelFormat::kNv12, MatrixStandard::kBt601, 6, false},
        BarCase{PixelFormat::kNv12, MatrixStandard::kBt601, 6, true},
        BarCase{PixelFormat::kNv12, MatrixStandard::kBt709, 1, false},
        BarCase{PixelFormat::kNv12, MatrixStandard::kBt709, 1, true},
        BarCase{PixelFormat::kP010, MatrixStandard::kBt601, 6, false},
        BarCase{PixelFormat::kP010, MatrixStandard::kBt601, 6, true},
        BarCase{PixelFormat::kP010, MatrixStandard::kBt709, 1, false},
        BarCase{PixelFormat::kP010, MatrixStandard::kBt709, 1, true}));

class CoreVideoGoldenFrameTest : public ::testing::TestWithParam<GoldenCase> {};

TEST_P(CoreVideoGoldenFrameTest, ImportedBuffersMatchTheCpuReferenceFrame) {
  const GoldenCase& test = GetParam();
  auto presenter = CreateSized(PresenterBackend::kMetal, testing::Size(64, 48));
  if (presenter == nullptr) {
    GTEST_SKIP() << "The presenter is unavailable";
  }
  ColorSpace color;
  color.matrix = test.matrix_code;
  color.full_range = test.full_range;
  color.chroma_siting = test.siting;
  const TestFrame frame = MakeDetailFrame(test.format, color);
  const RgbaImage actual = RenderImported(*presenter, frame, test.full_range);
  ExpectWithin(actual, ReferenceRender(frame), kGoldenMaxTolerance,
               kGoldenMeanTolerance);
  ExpectWithin(actual, Render(*presenter, frame), 0, 0.0);
}

INSTANTIATE_TEST_SUITE_P(
    FormatsRangesAndSiting, CoreVideoGoldenFrameTest,
    ::testing::Values(
        GoldenCase{PixelFormat::kNv12, 1, false, ChromaSiting::kUnspecified},
        GoldenCase{PixelFormat::kNv12, 6, true, ChromaSiting::kCenter},
        GoldenCase{PixelFormat::kNv12, 1, true, ChromaSiting::kLeft},
        GoldenCase{PixelFormat::kP010, 1, false, ChromaSiting::kLeft},
        GoldenCase{PixelFormat::kP010, 6, false, ChromaSiting::kCenter},
        GoldenCase{PixelFormat::kP010, 9, true, ChromaSiting::kTopLeft}));

std::unique_ptr<MetalPresenter> CreateToneMappingMetal() {
  MetalPresenterOptions options;
  options.offscreen_logical_size = testing::Size(128, 32);
  absl::StatusOr<std::unique_ptr<MetalPresenter>> presenter =
      MetalPresenter::Create(options);
  if (!presenter.ok()) {
    if (testing::GpuRequired()) {
      ADD_FAILURE() << "A Metal device is required: " << presenter.status();
    }
    return nullptr;
  }
  return *std::move(presenter);
}

template <typename HdrPresenter>
RgbaImage RenderHdr(HdrPresenter& presenter, const DecodedVideoFrame& frame,
                    ToneMappingAlgorithm algorithm,
                    const HdrStaticMetadata& metadata = {}) {
  PresentRequest request;
  request.frame = &frame;
  request.hdr_static_metadata = metadata;
  request.tone_mapping = algorithm;
  EXPECT_TRUE(presenter.Present(request).ok());
  absl::StatusOr<RgbaImage> image = presenter.ReadbackTarget();
  EXPECT_TRUE(image.ok()) << image.status();
  return image.ok() ? *std::move(image) : RgbaImage{};
}

void ExpectToneMapReference(const RgbaImage& image, const TestFrame& frame,
                            const ToneMapCase& test) {
  ASSERT_EQ(image.size, (testing::Size(128, 32)));
  const HdrTransfer transfer = ClassifyTransfer(test.transfer);
  const LuminanceRange source = SourceRange(transfer, {});
  for (int32_t bar = 0; bar < 8; ++bar) {
    const int32_t x = (bar * 16) + 8;
    const LinearRgb expected =
        ToneMapToSdr(DecodedSignal(frame, x, 16), transfer, source,
                     test.algorithm, kReferenceWhiteNits);
    const Pixel actual = PixelAt(image, x, 16);
    EXPECT_NEAR(actual.red, EncodeBt1886(expected.at(0)) * 255.0,
                kToneMapTolerance)
        << bar;
    EXPECT_NEAR(actual.green, EncodeBt1886(expected.at(1)) * 255.0,
                kToneMapTolerance)
        << bar;
    EXPECT_NEAR(actual.blue, EncodeBt1886(expected.at(2)) * 255.0,
                kToneMapTolerance)
        << bar;
  }
}

std::vector<ToneMapCase> ToneMapCases() {
  return {ToneMapCase{.transfer = kPqCode,
                      .algorithm = ToneMappingAlgorithm::kBt2390,
                      .bars = PqBars()},
          ToneMapCase{.transfer = kPqCode,
                      .algorithm = ToneMappingAlgorithm::kClip,
                      .bars = PqBars()},
          ToneMapCase{.transfer = kHlgCode,
                      .algorithm = ToneMappingAlgorithm::kBt2390,
                      .bars = HlgBars()}};
}

class MetalToneMapGoldenTest : public ::testing::TestWithParam<ToneMapCase> {};

TEST_P(MetalToneMapGoldenTest, HdrBarsMatchTheCpuToneMapReference) {
  const ToneMapCase& test = GetParam();
  auto presenter = CreateToneMappingMetal();
  if (presenter == nullptr) {
    GTEST_SKIP() << "The presenter is unavailable";
  }
  const TestFrame frame = MakeHdrBarFrame(test.transfer, test.bars);
  ExpectToneMapReference(RenderHdr(*presenter, frame.Frame(), test.algorithm),
                         frame, test);
}

TEST_P(MetalToneMapGoldenTest, ImportedHdrBuffersMatchUploadedFrames) {
  const ToneMapCase& test = GetParam();
  auto presenter = CreateToneMappingMetal();
  if (presenter == nullptr) {
    GTEST_SKIP() << "The presenter is unavailable";
  }
  const TestFrame frame = MakeHdrBarFrame(test.transfer, test.bars);
  const DecodedVideoFrame imported = testing::MakeCoreVideoFrame(frame, false);
  ASSERT_NE(imported.storage, nullptr);
  const RgbaImage uploaded =
      RenderHdr(*presenter, frame.Frame(), test.algorithm);
  const RgbaImage image = RenderHdr(*presenter, imported, test.algorithm);
  ExpectToneMapReference(image, frame, test);
  ExpectWithin(image, uploaded, 0, 0.0);
}

INSTANTIATE_TEST_SUITE_P(PqAndHlg, MetalToneMapGoldenTest,
                         ::testing::ValuesIn(ToneMapCases()));

class MetalToneMapParityTest
    : public GpuTest,
      public ::testing::WithParamInterface<ToneMapCase> {};

TEST_P(MetalToneMapParityTest, MetalMatchesTheSdlGpuShader) {
  const ToneMapCase& test = GetParam();
  GpuPresenterOptions options;
  options.offscreen_logical_size = testing::Size(128, 32);
  auto gpu = CreatePresenter(options);
  auto metal = CreateToneMappingMetal();
  if (gpu == nullptr || metal == nullptr) {
    GTEST_SKIP() << "A presenter is unavailable";
  }
  const TestFrame frame = MakeHdrBarFrame(test.transfer, test.bars);
  const RgbaImage expected = RenderHdr(*gpu, frame.Frame(), test.algorithm);
  const RgbaImage actual = RenderHdr(*metal, frame.Frame(), test.algorithm);
  ASSERT_EQ(actual.size, expected.size);
  for (int32_t bar = 0; bar < 8; ++bar) {
    const int32_t x = (bar * 16) + 8;
    const Pixel want = PixelAt(expected, x, 16);
    const Pixel got = PixelAt(actual, x, 16);
    EXPECT_NEAR(got.red, want.red, 1) << bar;
    EXPECT_NEAR(got.green, want.green, 1) << bar;
    EXPECT_NEAR(got.blue, want.blue, 1) << bar;
  }
}

INSTANTIATE_TEST_SUITE_P(PqAndHlg, MetalToneMapParityTest,
                         ::testing::ValuesIn(ToneMapCases()));

TEST(MetalToneMapTest, ContentLightLevelChangesTheToneMap) {
  auto presenter = CreateToneMappingMetal();
  if (presenter == nullptr) {
    GTEST_SKIP() << "The presenter is unavailable";
  }
  std::array<testing::Rgb, 8> bars{};
  const double signal = NitsToPq(800.0);
  bars.fill(testing::Rgb{.red = signal, .green = signal, .blue = signal});
  const TestFrame frame = MakeHdrBarFrame(kPqCode, bars);
  HdrStaticMetadata bright;
  bright.max_content_light_level = 4000;
  const int default_peak = PixelAt(RenderHdr(*presenter, frame.Frame(),
                                             ToneMappingAlgorithm::kBt2390),
                                   64, 16)
                               .green;
  const int content_peak =
      PixelAt(RenderHdr(*presenter, frame.Frame(),
                        ToneMappingAlgorithm::kBt2390, bright),
              64, 16)
          .green;
  EXPECT_GT(default_peak, 0);
  EXPECT_LT(content_peak, default_peak);
}

TEST(MetalToneMapTest, SdrFramesKeepTheSdrConversion) {
  auto presenter = CreateToneMappingMetal();
  if (presenter == nullptr) {
    GTEST_SKIP() << "The presenter is unavailable";
  }
  std::array<testing::Rgb, 8> bars{};
  bars.fill(testing::Rgb{.red = 0.5, .green = 0.5, .blue = 0.5});
  const TestFrame frame = MakeHdrBarFrame(1, bars);
  EXPECT_NEAR(PixelAt(RenderHdr(*presenter, frame.Frame(),
                                ToneMappingAlgorithm::kBt2390),
                      64, 16)
                  .green,
              0.5 * 255.0, kColourBarTolerance);
}

#endif

}
}
