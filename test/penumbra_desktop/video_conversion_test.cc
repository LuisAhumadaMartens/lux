#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "penumbra/desktop/video/color_conversion.h"
#include "penumbra/desktop/video/plane_layout.h"
#include "penumbra/desktop/video/video_geometry.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/stream_info.h"
#include "test_frames.h"

namespace penumbra::desktop {
namespace {

using testing::Quantize;
using testing::Rgb;
using testing::Yuv;

std::array<double, 3> Apply(const ConversionParams& params, double luma,
                            double blue, double red) {
  const std::array<double, 3> raw = {luma, blue, red};
  std::array<double, 3> yuv{};
  for (size_t index = 0; index < 3; ++index) {
    yuv.at(index) =
        (raw.at(index) * params.scale.at(index)) + params.bias.at(index);
  }
  std::array<double, 3> rgb{};
  for (size_t row = 0; row < 3; ++row) {
    const std::array<float, 4>& weights = params.matrix.at(row);
    rgb.at(row) = (weights.at(0) * yuv.at(0)) + (weights.at(1) * yuv.at(1)) +
                  (weights.at(2) * yuv.at(2));
  }
  return rgb;
}

double Normalized(uint16_t code, int bit_depth) {
  if (bit_depth == 8) {
    return code / 255.0;
  }
  return (code * 64.0) / 65535.0;
}

TEST(MatrixStandardTest, FollowsH273CodePoints) {
  EXPECT_EQ(ResolveMatrixStandard(1, 640, 360), MatrixStandard::kBt709);
  EXPECT_EQ(ResolveMatrixStandard(5, 1920, 1080), MatrixStandard::kBt601);
  EXPECT_EQ(ResolveMatrixStandard(6, 1920, 1080), MatrixStandard::kBt601);
  EXPECT_EQ(ResolveMatrixStandard(9, 640, 360), MatrixStandard::kBt2020);
}

TEST(MatrixStandardTest, GuessesFromResolutionWhenUnspecified) {
  EXPECT_EQ(ResolveMatrixStandard(ColorSpace::kUnspecified, 720, 576),
            MatrixStandard::kBt601);
  EXPECT_EQ(ResolveMatrixStandard(ColorSpace::kUnspecified, 1280, 720),
            MatrixStandard::kBt709);
  EXPECT_EQ(ResolveMatrixStandard(ColorSpace::kUnspecified, 3840, 2160),
            MatrixStandard::kBt709);
}

TEST(PlaneLayoutTest, DescribesEachCpuFormat) {
  const PlaneLayout i420 = *DescribePlanes(PixelFormat::kI420, 5, 3);
  EXPECT_EQ(i420.plane_count, 3U);
  EXPECT_EQ(i420.planes[1].width, 3);
  EXPECT_EQ(i420.planes[1].height, 2);
  EXPECT_FALSE(i420.semi_planar);

  const PlaneLayout nv12 = *DescribePlanes(PixelFormat::kNv12, 16, 8);
  EXPECT_EQ(nv12.plane_count, 2U);
  EXPECT_EQ(nv12.planes[1].format, PlaneTexelFormat::kR8G8);
  EXPECT_EQ(nv12.planes[1].RowBytes(), 16U);
  EXPECT_TRUE(nv12.semi_planar);

  const PlaneLayout p010 = *DescribePlanes(PixelFormat::kP010, 16, 8);
  EXPECT_EQ(p010.planes[0].format, PlaneTexelFormat::kR16);
  EXPECT_EQ(p010.planes[1].format, PlaneTexelFormat::kR16G16);
  EXPECT_EQ(p010.planes[1].bytes_per_texel, 4);
  EXPECT_EQ(p010.bit_depth, 10);
}

TEST(PlaneLayoutTest, RejectsUnsupportedFormatsAndSizes) {
  EXPECT_FALSE(DescribePlanes(PixelFormat::kOpaque, 16, 16).has_value());
  EXPECT_FALSE(DescribePlanes(PixelFormat::kUnknown, 16, 16).has_value());
  EXPECT_FALSE(DescribePlanes(PixelFormat::kI420, 0, 16).has_value());
}

struct ConversionCase {
  PixelFormat format;
  MatrixStandard standard;
  uint8_t matrix_code;
  bool full_range;
};

class ConversionParamsTest : public ::testing::TestWithParam<ConversionCase> {};

TEST_P(ConversionParamsTest, DecodesEncodedColourBars) {
  const ConversionCase& test = GetParam();
  ColorSpace color;
  color.matrix = test.matrix_code;
  color.full_range = test.full_range;
  const std::optional<ConversionParams> params =
      ComputeConversionParams(test.format, color, 64, 64);
  ASSERT_TRUE(params.has_value());
  const int bit_depth = test.format == PixelFormat::kP010 ? 10 : 8;
  const double tolerance = bit_depth == 8 ? 0.012 : 0.004;
  for (const Rgb& bar : testing::ColourBars()) {
    const Yuv yuv = testing::Encode(bar, test.standard);
    const std::array<double, 3> rgb = Apply(
        *params,
        Normalized(Quantize(yuv.luma, bit_depth, false, test.full_range),
                   bit_depth),
        Normalized(
            Quantize(yuv.blue_difference, bit_depth, true, test.full_range),
            bit_depth),
        Normalized(
            Quantize(yuv.red_difference, bit_depth, true, test.full_range),
            bit_depth));
    EXPECT_NEAR(std::clamp(rgb.at(0), 0.0, 1.0), bar.red, tolerance);
    EXPECT_NEAR(std::clamp(rgb.at(1), 0.0, 1.0), bar.green, tolerance);
    EXPECT_NEAR(std::clamp(rgb.at(2), 0.0, 1.0), bar.blue, tolerance);
  }
}

INSTANTIATE_TEST_SUITE_P(
    AllFormatsMatricesAndRanges, ConversionParamsTest,
    ::testing::Values(
        ConversionCase{PixelFormat::kI420, MatrixStandard::kBt601, 6, false},
        ConversionCase{PixelFormat::kI420, MatrixStandard::kBt601, 6, true},
        ConversionCase{PixelFormat::kI420, MatrixStandard::kBt709, 1, false},
        ConversionCase{PixelFormat::kI420, MatrixStandard::kBt709, 1, true},
        ConversionCase{PixelFormat::kNv12, MatrixStandard::kBt709, 1, false},
        ConversionCase{PixelFormat::kNv12, MatrixStandard::kBt601, 5, true},
        ConversionCase{PixelFormat::kP010, MatrixStandard::kBt709, 1, false},
        ConversionCase{PixelFormat::kP010, MatrixStandard::kBt709, 1, true},
        ConversionCase{PixelFormat::kP010, MatrixStandard::kBt2020, 9, false}));

TEST(ConversionParamsTest, MatricesDifferBetweenStandards) {
  ColorSpace bt601;
  bt601.matrix = 6;
  ColorSpace bt709;
  bt709.matrix = 1;
  const auto a = ComputeConversionParams(PixelFormat::kI420, bt601, 64, 64);
  const auto b = ComputeConversionParams(PixelFormat::kI420, bt709, 64, 64);
  ASSERT_TRUE(a.has_value());
  ASSERT_TRUE(b.has_value());
  EXPECT_GT(std::abs(a->matrix.at(1).at(1) - b->matrix.at(1).at(1)), 0.05F);
  EXPECT_GT(std::abs(a->matrix.at(0).at(2) - b->matrix.at(0).at(2)), 0.05F);
}

TEST(ConversionParamsTest, SitingShiftsChromaCoordinates) {
  const auto transform = [](ChromaSiting siting) {
    ColorSpace color;
    color.chroma_siting = siting;
    return ComputeConversionParams(PixelFormat::kI420, color, 64, 32)
        ->chroma_transform;
  };
  const auto left = transform(ChromaSiting::kLeft);
  const auto center = transform(ChromaSiting::kCenter);
  const auto top_left = transform(ChromaSiting::kTopLeft);
  const auto unspecified = transform(ChromaSiting::kUnspecified);
  EXPECT_FLOAT_EQ(left[2], 0.25F / 32.0F);
  EXPECT_FLOAT_EQ(left[3], 0.0F);
  EXPECT_FLOAT_EQ(center[2], 0.0F);
  EXPECT_FLOAT_EQ(center[3], 0.0F);
  EXPECT_FLOAT_EQ(top_left[2], 0.25F / 32.0F);
  EXPECT_FLOAT_EQ(top_left[3], 0.25F / 16.0F);
  EXPECT_EQ(unspecified, left);
}

TEST(ConversionParamsTest, RejectsFormatsWithoutPlanes) {
  EXPECT_FALSE(
      ComputeConversionParams(PixelFormat::kOpaque, ColorSpace{}, 16, 16)
          .has_value());
}

std::array<float, 2> SourceOf(const ConversionParams& params, float u,
                              float v) {
  return {
      (params.source_u[0] * u) + (params.source_u[1] * v) + params.source_u[2],
      (params.source_v[0] * u) + (params.source_v[1] * v) + params.source_v[2]};
}

TEST(ConversionParamsTest, AnUnrotatedPictureSamplesWhereItDraws) {
  const auto params =
      ComputeConversionParams(PixelFormat::kI420, ColorSpace{}, 64, 32);
  ASSERT_TRUE(params.has_value());
  EXPECT_EQ(SourceOf(*params, 0.0F, 0.0F), (std::array<float, 2>{0.0F, 0.0F}));
  EXPECT_EQ(SourceOf(*params, 0.3F, 0.7F), (std::array<float, 2>{0.3F, 0.7F}));
  EXPECT_EQ(SourceOf(ConversionParams{}, 0.3F, 0.7F),
            (std::array<float, 2>{0.3F, 0.7F}));
}

TEST(ConversionParamsTest, ARotationTurnsTheSourceCornersClockwise) {
  struct Corner {
    float u;
    float v;
  };
  struct Turn {
    VideoRotation rotation;
    Corner top_left;
    Corner top_right;
    Corner bottom_left;
  };
  for (const Turn& turn : {Turn{.rotation = VideoRotation::kNone,
                                .top_left = {.u = 0.0F, .v = 0.0F},
                                .top_right = {.u = 1.0F, .v = 0.0F},
                                .bottom_left = {.u = 0.0F, .v = 1.0F}},
                           Turn{.rotation = VideoRotation::k90,
                                .top_left = {.u = 0.0F, .v = 1.0F},
                                .top_right = {.u = 0.0F, .v = 0.0F},
                                .bottom_left = {.u = 1.0F, .v = 1.0F}},
                           Turn{.rotation = VideoRotation::k180,
                                .top_left = {.u = 1.0F, .v = 1.0F},
                                .top_right = {.u = 0.0F, .v = 1.0F},
                                .bottom_left = {.u = 1.0F, .v = 0.0F}},
                           Turn{.rotation = VideoRotation::k270,
                                .top_left = {.u = 1.0F, .v = 0.0F},
                                .top_right = {.u = 1.0F, .v = 1.0F},
                                .bottom_left = {.u = 0.0F, .v = 0.0F}}}) {
    SCOPED_TRACE(VideoRotationDegrees(turn.rotation));
    const auto params = ComputeConversionParams(
        PixelFormat::kNv12, ColorSpace{}, 64, 32, turn.rotation);
    ASSERT_TRUE(params.has_value());
    EXPECT_EQ(SourceOf(*params, 0.0F, 0.0F),
              (std::array<float, 2>{turn.top_left.u, turn.top_left.v}));
    EXPECT_EQ(SourceOf(*params, 1.0F, 0.0F),
              (std::array<float, 2>{turn.top_right.u, turn.top_right.v}));
    EXPECT_EQ(SourceOf(*params, 0.0F, 1.0F),
              (std::array<float, 2>{turn.bottom_left.u, turn.bottom_left.v}));
  }
}

TEST(OrientPictureTest, AQuarterTurnSwapsTheSizeAndInvertsTheSampleAspect) {
  for (const VideoRotation rotation :
       {VideoRotation::kNone, VideoRotation::k180}) {
    const PictureShape shape =
        OrientPicture(testing::Size(720, 576), Rational::Of(16, 15), rotation);
    EXPECT_EQ(shape.size, testing::Size(720, 576));
    EXPECT_EQ(shape.sample_aspect_ratio, Rational::Of(16, 15));
  }
  for (const VideoRotation rotation :
       {VideoRotation::k90, VideoRotation::k270}) {
    const PictureShape shape =
        OrientPicture(testing::Size(720, 576), Rational::Of(16, 15), rotation);
    EXPECT_EQ(shape.size, testing::Size(576, 720));
    EXPECT_EQ(shape.sample_aspect_ratio, Rational::Of(15, 16));
    const auto aspect =
        ComputeDisplayAspect(shape.size, shape.sample_aspect_ratio);
    ASSERT_TRUE(aspect.has_value());
    EXPECT_EQ(aspect->numerator, 3);
    EXPECT_EQ(aspect->denominator, 4);
  }
}

TEST(OrientPictureTest, AnInvalidSampleAspectStaysInvalid) {
  const PictureShape shape =
      OrientPicture(testing::Size(160, 90), Rational(), VideoRotation::k90);
  EXPECT_EQ(shape.size, testing::Size(90, 160));
  EXPECT_FALSE(shape.sample_aspect_ratio.is_positive());
  EXPECT_EQ(FitVideoInTarget(shape.size, testing::Size(320, 320),
                             shape.sample_aspect_ratio, std::nullopt),
            (testing::Rect(70, 0, 180, 320)));
}

TEST(OrientPictureTest, APortraitRecordingFillsAPortraitBox) {
  const PictureShape shape = OrientPicture(
      testing::Size(1920, 1080), Rational::Of(1, 1), VideoRotation::k90);
  EXPECT_EQ(FitVideoInTarget(shape.size, testing::Size(1080, 1920),
                             shape.sample_aspect_ratio, std::nullopt),
            (testing::Rect(0, 0, 1080, 1920)));
  EXPECT_EQ(FitVideoInTarget(shape.size, testing::Size(1920, 1080),
                             shape.sample_aspect_ratio, std::nullopt),
            (testing::Rect(656, 0, 608, 1080)));
}

TEST(DisplayAspectTest, AppliesSampleAspectRatio) {
  const auto pal =
      ComputeDisplayAspect(testing::Size(720, 576), Rational::Of(16, 15));
  ASSERT_TRUE(pal.has_value());
  EXPECT_EQ(pal->numerator, 4);
  EXPECT_EQ(pal->denominator, 3);
  const auto square =
      ComputeDisplayAspect(testing::Size(1920, 1080), Rational::Of(1, 1));
  ASSERT_TRUE(square.has_value());
  EXPECT_EQ(square->numerator, 16);
  EXPECT_EQ(square->denominator, 9);
  const auto narrow =
      ComputeDisplayAspect(testing::Size(720, 480), Rational::Of(8, 9));
  ASSERT_TRUE(narrow.has_value());
  EXPECT_EQ(narrow->numerator, 4);
  EXPECT_EQ(narrow->denominator, 3);
}

TEST(DisplayAspectTest, RejectsInvalidInput) {
  EXPECT_FALSE(ComputeDisplayAspect(testing::Size(0, 480), Rational::Of(1, 1))
                   .has_value());
  EXPECT_FALSE(
      ComputeDisplayAspect(testing::Size(720, 480), Rational()).has_value());
}

TEST(FitInsideTest, LetterboxesAndPillarboxes) {
  const DisplayAspect wide = testing::Aspect(16, 9);
  EXPECT_EQ(FitInside(testing::Rect(0, 0, 800, 800), wide),
            (testing::Rect(0, 175, 800, 450)));
  EXPECT_EQ(FitInside(testing::Rect(0, 0, 1600, 600), wide),
            (testing::Rect(266, 0, 1067, 600)));
  EXPECT_EQ(FitInside(testing::Rect(0, 0, 1600, 900), wide),
            (testing::Rect(0, 0, 1600, 900)));
  EXPECT_EQ(FitInside(testing::Rect(10, 20, 640, 480), testing::Aspect(4, 3)),
            (testing::Rect(10, 20, 640, 480)));
}

TEST(FitInsideTest, KeepsAtLeastOnePixel) {
  const PixelRect tiny =
      FitInside(testing::Rect(0, 0, 100, 1), testing::Aspect(16, 9));
  EXPECT_GE(tiny.width, 1);
  EXPECT_GE(tiny.height, 1);
  EXPECT_EQ(FitInside(testing::Rect(0, 0, 0, 10), testing::Aspect(1, 1)).width,
            0);
}

TEST(FitVideoInTargetTest, UsesTheTargetWhenThereAreNoBounds) {
  EXPECT_EQ(FitVideoInTarget(testing::Size(160, 90), testing::Size(320, 320),
                             Rational::Of(1, 1), std::nullopt),
            (testing::Rect(0, 70, 320, 180)));
}

TEST(FitVideoInTargetTest, AppliesTheSampleAspectRatio) {
  EXPECT_EQ(FitVideoInTarget(testing::Size(720, 480), testing::Size(800, 480),
                             Rational::Of(8, 9), std::nullopt),
            (testing::Rect(80, 0, 640, 480)));
}

TEST(FitVideoInTargetTest, FitsInsideTheBounds) {
  EXPECT_EQ(
      FitVideoInTarget(testing::Size(64, 64), testing::Size(200, 200),
                       Rational::Of(1, 1), testing::Rect(100, 100, 100, 100)),
      (testing::Rect(100, 100, 100, 100)));
}

TEST(FitVideoInTargetTest, FallsBackToThePixelAspectForAnInvalidRatio) {
  EXPECT_EQ(FitVideoInTarget(testing::Size(160, 90), testing::Size(320, 320),
                             Rational(), std::nullopt),
            (testing::Rect(0, 70, 320, 180)));
}

TEST(PlaceVideoInTargetTest, ContainLeavesTheWholePictureInsideTheBox) {
  const VideoPlacement placement =
      PlaceVideoInTarget(testing::Size(640, 480), testing::Size(1600, 900),
                         Rational::Of(1, 1), std::nullopt, VideoFit::kContain);
  EXPECT_EQ(placement.picture, (testing::Rect(200, 0, 1200, 900)));
  EXPECT_EQ(placement.visible, placement.picture);
}

TEST(PlaceVideoInTargetTest, CoverFillsTheBoxAndCropsTheOverflow) {
  const VideoPlacement narrow =
      PlaceVideoInTarget(testing::Size(640, 480), testing::Size(1600, 900),
                         Rational::Of(1, 1), std::nullopt, VideoFit::kCover);
  EXPECT_EQ(narrow.picture, (testing::Rect(0, -150, 1600, 1200)));
  EXPECT_EQ(narrow.visible, (testing::Rect(0, 0, 1600, 900)));

  const VideoPlacement wide =
      PlaceVideoInTarget(testing::Size(2560, 1080), testing::Size(1600, 900),
                         Rational::Of(1, 1), std::nullopt, VideoFit::kCover);
  EXPECT_EQ(wide.picture, (testing::Rect(-267, 0, 2133, 900)));
  EXPECT_EQ(wide.visible, (testing::Rect(0, 0, 1600, 900)));
}

TEST(PlaceVideoInTargetTest, StretchTakesTheWholeBox) {
  for (const PixelSize frame :
       {testing::Size(640, 480), testing::Size(2560, 1080)}) {
    const VideoPlacement placement =
        PlaceVideoInTarget(frame, testing::Size(1600, 900), Rational::Of(1, 1),
                           std::nullopt, VideoFit::kStretch);
    EXPECT_EQ(placement.picture, (testing::Rect(0, 0, 1600, 900)));
    EXPECT_EQ(placement.visible, placement.picture);
  }
}

TEST(PlaceVideoInTargetTest, TheBoundsAreTheBoxForEveryFit) {
  const std::optional<PixelRect> bounds = testing::Rect(100, 50, 800, 450);
  EXPECT_EQ(
      PlaceVideoInTarget(testing::Size(640, 480), testing::Size(1600, 900),
                         Rational::Of(1, 1), bounds, VideoFit::kCover)
          .visible,
      (testing::Rect(100, 50, 800, 450)));
  EXPECT_EQ(
      PlaceVideoInTarget(testing::Size(640, 480), testing::Size(1600, 900),
                         Rational::Of(1, 1), bounds, VideoFit::kStretch)
          .visible,
      (testing::Rect(100, 50, 800, 450)));
  EXPECT_EQ(
      PlaceVideoInTarget(testing::Size(640, 480), testing::Size(1600, 900),
                         Rational::Of(1, 1), bounds, VideoFit::kContain)
          .visible,
      (testing::Rect(200, 50, 600, 450)));
}

TEST(PlaceVideoInTargetTest, CoverUsesTheSampleAspectRatio) {
  const VideoPlacement placement =
      PlaceVideoInTarget(testing::Size(720, 480), testing::Size(800, 480),
                         Rational::Of(8, 9), std::nullopt, VideoFit::kCover);
  EXPECT_EQ(placement.picture, (testing::Rect(0, -60, 800, 600)));
  EXPECT_EQ(placement.visible, (testing::Rect(0, 0, 800, 480)));
}

TEST(PlaceVideoInTargetTest, AnEmptyBoxHasNothingToShow) {
  for (const VideoFit fit :
       {VideoFit::kContain, VideoFit::kCover, VideoFit::kStretch}) {
    const VideoPlacement placement =
        PlaceVideoInTarget(testing::Size(640, 480), testing::Size(0, 900),
                           Rational::Of(1, 1), std::nullopt, fit);
    EXPECT_EQ(placement.visible.width, 0);
    EXPECT_EQ(placement.visible.height, 0);
  }
}

TEST(IntersectTest, ClipsToTheOverlapAndReportsNoOverlapAsEmpty) {
  EXPECT_EQ(IntersectPixelRects(testing::Rect(-10, -10, 50, 50),
                                testing::Rect(0, 0, 100, 100)),
            (testing::Rect(0, 0, 40, 40)));
  const PixelRect apart = IntersectPixelRects(testing::Rect(0, 0, 10, 10),
                                              testing::Rect(20, 20, 10, 10));
  EXPECT_EQ(apart.width, 0);
  EXPECT_EQ(apart.height, 0);
}

TEST(PixelDensityTest, ScalesLogicalSizeToPixels) {
  EXPECT_EQ(ScaleToPixels(testing::Size(640, 360), 2.0F),
            (testing::Size(1280, 720)));
  EXPECT_EQ(ScaleToPixels(testing::Size(641, 361), 1.5F),
            (testing::Size(962, 542)));
  EXPECT_EQ(ScaleToPixels(testing::Size(640, 360), 0.0F), (PixelSize{}));
}

}
}
