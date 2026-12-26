#include "umbra/theme/raster.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numbers>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/str_cat.h"
#include "gtest/gtest.h"
#include "umbra/theme/default_icons.h"
#include "umbra/theme/svg_icon.h"

namespace umbra::theme {
namespace {

std::string Svg(std::string_view view_box, std::string_view body) {
  return absl::StrCat("<svg viewBox='", view_box, "'>", body, "</svg>");
}

CoverageBitmap Render(const std::string& svg, int width, int height) {
  const auto icon = ReadSvgIcon(svg);
  EXPECT_TRUE(icon.ok()) << icon.status();
  if (!icon.ok()) {
    return {};
  }
  auto bitmap = RasteriseIcon(*icon, width, height);
  EXPECT_TRUE(bitmap.ok()) << bitmap.status();
  return bitmap.ok() ? *bitmap : CoverageBitmap{};
}

absl::Status RenderStatus(const std::string& svg, int width, int height) {
  const auto icon = ReadSvgIcon(svg);
  EXPECT_TRUE(icon.ok()) << icon.status();
  if (!icon.ok()) {
    return icon.status();
  }
  return RasteriseIcon(*icon, width, height).status();
}

int At(const CoverageBitmap& bitmap, int x, int y) {
  return bitmap.pixels[(static_cast<size_t>(y) * bitmap.width) + x];
}

double Area(const CoverageBitmap& bitmap) {
  double sum = 0;
  for (const std::uint8_t value : bitmap.pixels) {
    sum += value;
  }
  return sum / 255.0;
}

TEST(RasteriseIcon, FillsAlignedRectangleExactly) {
  const auto bitmap =
      Render(Svg("0 0 8 8", "<rect x='2' y='2' width='4' height='4'/>"), 8, 8);
  for (int y = 0; y < 8; ++y) {
    for (int x = 0; x < 8; ++x) {
      const bool inside = x >= 2 && x < 6 && y >= 2 && y < 6;
      EXPECT_EQ(At(bitmap, x, y), inside ? 255 : 0) << x << "," << y;
    }
  }
}

TEST(RasteriseIcon, CoversFractionalEdgesProportionally) {
  const auto bitmap = Render(
      Svg("0 0 8 8", "<rect x='1.5' y='1.25' width='3' height='2'/>"), 8, 8);
  EXPECT_EQ(At(bitmap, 1, 2), 128);
  EXPECT_EQ(At(bitmap, 4, 2), 128);
  EXPECT_EQ(At(bitmap, 2, 2), 255);
  EXPECT_EQ(At(bitmap, 2, 1), 191);
  EXPECT_EQ(At(bitmap, 2, 3), 64);
  EXPECT_NEAR(Area(bitmap), 6.0, 0.02);
}

TEST(RasteriseIcon, DefaultsToCurrentColourFill) {
  const auto bitmap = Render(Svg("0 0 4 4", "<path d='M0 0H4V4H0Z'/>"), 4, 4);
  EXPECT_EQ(Area(bitmap), 16.0);
}

TEST(RasteriseIcon, NoneFillDrawsNothing) {
  const auto bitmap = Render(
      Svg("0 0 4 4", "<g fill='none'><path d='M0 0H4V4H0Z'/></g>"), 4, 4);
  EXPECT_EQ(Area(bitmap), 0.0);
}

TEST(RasteriseIcon, TriangleAreaMatchesGeometry) {
  const auto bitmap = Render(Svg("0 0 8 8", "<path d='M0 0L8 0L0 8Z'/>"), 8, 8);
  EXPECT_NEAR(Area(bitmap), 32.0, 0.35);
}

TEST(RasteriseIcon, ScalesWithTheBitmap) {
  const std::string svg = Svg("0 0 24 24", "<circle cx='12' cy='12' r='8'/>");
  const double one = Area(Render(svg, 24, 24));
  const double two = Area(Render(svg, 48, 48));
  const double three = Area(Render(svg, 72, 72));
  const double exact = std::numbers::pi * 64;
  EXPECT_NEAR(one, exact, exact * 0.005);
  EXPECT_NEAR(two, exact * 4, exact * 4 * 0.003);
  EXPECT_NEAR(three, exact * 9, exact * 9 * 0.003);
}

TEST(RasteriseIcon, CentresTheViewBoxInANonSquareBitmap) {
  const auto bitmap = Render(Svg("0 0 4 4", "<path d='M0 0H4V4H0Z'/>"), 16, 8);
  EXPECT_EQ(At(bitmap, 3, 4), 0);
  EXPECT_EQ(At(bitmap, 4, 4), 255);
  EXPECT_EQ(At(bitmap, 11, 4), 255);
  EXPECT_EQ(At(bitmap, 12, 4), 0);
}

TEST(RasteriseIcon, HonoursTheViewBoxOrigin) {
  const auto bitmap =
      Render(Svg("10 10 4 4", "<path d='M10 10H12V12H10Z'/>"), 4, 4);
  EXPECT_EQ(At(bitmap, 0, 0), 255);
  EXPECT_EQ(At(bitmap, 1, 1), 255);
  EXPECT_EQ(At(bitmap, 2, 2), 0);
}

TEST(RasteriseIcon, AppliesTheFillRule) {
  const std::string body =
      "<path d='M0 0H8V8H0Z M2 2H6V6H2Z' fill-rule='RULE'/>";
  std::string nonzero = body;
  nonzero.replace(nonzero.find("RULE"), 4, "nonzero");
  std::string evenodd = body;
  evenodd.replace(evenodd.find("RULE"), 4, "evenodd");
  EXPECT_EQ(At(Render(Svg("0 0 8 8", nonzero), 8, 8), 4, 4), 255);
  EXPECT_EQ(At(Render(Svg("0 0 8 8", evenodd), 8, 8), 4, 4), 0);
  EXPECT_EQ(At(Render(Svg("0 0 8 8", evenodd), 8, 8), 1, 1), 255);
}

TEST(RasteriseIcon, OppositeWindingCutsAHoleUnderNonZero) {
  const auto bitmap =
      Render(Svg("0 0 8 8", "<path d='M0 0H8V8H0Z M2 2V6H6V2Z'/>"), 8, 8);
  EXPECT_EQ(At(bitmap, 4, 4), 0);
  EXPECT_EQ(At(bitmap, 1, 1), 255);
}

TEST(RasteriseIcon, FillsCubicCurves) {
  const auto bitmap = Render(
      Svg("0 0 8 8", "<path d='M0 4C0 -1.33 8 -1.33 8 4C8 9.33 0 9.33 0 4Z'/>"),
      16, 16);
  EXPECT_GT(Area(bitmap), 100.0);
  EXPECT_EQ(At(bitmap, 8, 8), 255);
  EXPECT_EQ(At(bitmap, 0, 0), 0);
}

TEST(RasteriseIcon, StrokesWithButtCaps) {
  const auto bitmap =
      Render(Svg("0 0 10 10",
                 "<path d='M1 5H9' fill='none' stroke='currentColor' "
                 "stroke-width='2'/>"),
             10, 10);
  EXPECT_NEAR(Area(bitmap), 16.0, 0.05);
  EXPECT_EQ(At(bitmap, 1, 4), 255);
  EXPECT_EQ(At(bitmap, 8, 5), 255);
  EXPECT_EQ(At(bitmap, 0, 4), 0);
  EXPECT_EQ(At(bitmap, 9, 5), 0);
  EXPECT_EQ(At(bitmap, 4, 3), 0);
  EXPECT_EQ(At(bitmap, 4, 6), 0);
}

TEST(RasteriseIcon, StrokesWithSquareAndRoundCaps) {
  const std::string line =
      "<path d='M2 5H8' fill='none' stroke='currentColor' stroke-width='2' "
      "stroke-linecap='CAP'/>";
  std::string square = line;
  square.replace(square.find("CAP"), 3, "square");
  std::string round = line;
  round.replace(round.find("CAP"), 3, "round");
  EXPECT_NEAR(Area(Render(Svg("0 0 10 10", square), 10, 10)), 16.0, 0.05);
  EXPECT_NEAR(Area(Render(Svg("0 0 10 10", round), 10, 10)),
              12.0 + std::numbers::pi, 0.15);
}

std::string Corner(std::string_view join, std::string_view extra = "") {
  return absl::StrCat(
      "<path d='M2 8V2H8' fill='none' stroke='currentColor' stroke-width='2' "
      "stroke-linejoin='",
      join, "' ", extra, "/>");
}

TEST(RasteriseIcon, JoinsAtCorners) {
  const double miter = Area(Render(Svg("0 0 10 10", Corner("miter")), 10, 10));
  const double bevel = Area(Render(Svg("0 0 10 10", Corner("bevel")), 10, 10));
  const double round = Area(Render(Svg("0 0 10 10", Corner("round")), 10, 10));
  EXPECT_NEAR(miter, 24.0, 0.05);
  EXPECT_NEAR(bevel, 23.5, 0.05);
  EXPECT_NEAR(round, 23.0 + (std::numbers::pi / 4), 0.1);
}

TEST(RasteriseIcon, FallsBackToBevelBeyondTheMiterLimit) {
  const std::string sharp =
      "<path d='M1 1L9 5L1 9' fill='none' stroke='currentColor' "
      "stroke-width='1' stroke-miterlimit='LIMIT'/>";
  std::string low = sharp;
  low.replace(low.find("LIMIT"), 5, "1");
  std::string high = sharp;
  high.replace(high.find("LIMIT"), 5, "10");
  EXPECT_LT(Area(Render(Svg("0 0 12 10", low), 12, 10)),
            Area(Render(Svg("0 0 12 10", high), 12, 10)) - 0.2);
}

TEST(RasteriseIcon, ClosedStrokesJoinAllCorners) {
  const auto bitmap =
      Render(Svg("0 0 10 10",
                 "<rect x='2' y='2' width='6' height='6' fill='none' "
                 "stroke='currentColor' stroke-width='2'/>"),
             10, 10);
  EXPECT_NEAR(Area(bitmap), 64.0 - 16.0, 0.05);
  EXPECT_EQ(At(bitmap, 1, 1), 255);
  EXPECT_EQ(At(bitmap, 8, 8), 255);
  EXPECT_EQ(At(bitmap, 5, 5), 0);
}

TEST(RasteriseIcon, AppliesDashes) {
  const auto bitmap =
      Render(Svg("0 0 16 4",
                 "<path d='M0 2H16' fill='none' stroke='currentColor' "
                 "stroke-width='2' stroke-dasharray='4 4'/>"),
             16, 4);
  for (int x = 0; x < 16; ++x) {
    EXPECT_EQ(At(bitmap, x, 1), (x / 4) % 2 == 0 ? 255 : 0) << x;
  }
}

TEST(RasteriseIcon, ShiftsDashesByTheOffset) {
  const auto bitmap = Render(
      Svg("0 0 16 4",
          "<path d='M0 2H16' fill='none' stroke='currentColor' "
          "stroke-width='2' stroke-dasharray='4 4' stroke-dashoffset='2'/>"),
      16, 4);
  EXPECT_EQ(At(bitmap, 0, 1), 255);
  EXPECT_EQ(At(bitmap, 1, 1), 255);
  EXPECT_EQ(At(bitmap, 2, 1), 0);
  EXPECT_EQ(At(bitmap, 5, 1), 0);
  EXPECT_EQ(At(bitmap, 6, 1), 255);
}

TEST(RasteriseIcon, RepeatsOddDashLists) {
  const auto bitmap =
      Render(Svg("0 0 18 4",
                 "<path d='M0 2H18' fill='none' stroke='currentColor' "
                 "stroke-width='2' stroke-dasharray='3'/>"),
             18, 4);
  for (int x = 0; x < 18; ++x) {
    EXPECT_EQ(At(bitmap, x, 1), (x / 3) % 2 == 0 ? 255 : 0) << x;
  }
}

TEST(RasteriseIcon, DrawsDotsFromZeroLengthRoundDashes) {
  const auto bitmap = Render(
      Svg("0 0 16 4",
          "<path d='M2 2H14' fill='none' stroke='currentColor' "
          "stroke-width='2' stroke-linecap='round' stroke-dasharray='0 4'/>"),
      16, 4);
  EXPECT_GT(At(bitmap, 1, 1), 150);
  EXPECT_GT(At(bitmap, 5, 1), 150);
  EXPECT_GT(At(bitmap, 9, 1), 150);
  EXPECT_GT(At(bitmap, 13, 1), 150);
  EXPECT_EQ(At(bitmap, 3, 1), 0);
}

TEST(RasteriseIcon, MergesTheFirstAndLastDashOfAClosedPath) {
  const std::string stroke =
      "<rect x='2' y='2' width='6' height='6' fill='none' "
      "stroke='currentColor' stroke-width='2' stroke-dasharray='DASH'/>";
  std::string solid = stroke;
  solid.replace(solid.find("DASH"), 4, "1000");
  std::string merged = stroke;
  merged.replace(merged.find("DASH"), 4, "9 3' stroke-dashoffset='3");
  std::string split = stroke;
  split.replace(split.find("DASH"), 4, "9 3");
  const auto whole = Render(Svg("0 0 10 10", solid), 10, 10);
  const auto dashed = Render(Svg("0 0 10 10", merged), 10, 10);
  const auto broken = Render(Svg("0 0 10 10", split), 10, 10);
  EXPECT_NEAR(Area(whole), 48.0, 0.05);
  EXPECT_EQ(At(dashed, 1, 1), 255);
  EXPECT_EQ(At(broken, 1, 1), 0);
}

TEST(RasteriseIcon, RejectsDashPatternsThatAreTooFine) {
  const auto status =
      RenderStatus(Svg("0 0 1000 10",
                       "<path d='M0 5H1000' fill='none' stroke='currentColor' "
                       "stroke-dasharray='0.001'/>"),
                   64, 8);
  EXPECT_EQ(status.code(), absl::StatusCode::kResourceExhausted);
}

TEST(RasteriseIcon, RejectsDashesTooSmallToAdvance) {
  const auto status =
      RenderStatus(Svg("0 0 8 8",
                       "<path d='M0 4H8' fill='none' stroke='currentColor' "
                       "stroke-dasharray='1e-30'/>"),
                   8, 8);
  EXPECT_EQ(status.code(), absl::StatusCode::kResourceExhausted) << status;
}

TEST(RasteriseIcon, RejectsStrokesOutsideTheCoordinateRange) {
  for (const std::string_view stroke :
       {"stroke-width='1e308'", "stroke-width='1e200'",
        "stroke-dasharray='1e308 1e308'",
        "stroke-dasharray='1' stroke-dashoffset='1e308'"}) {
    const auto status = RenderStatus(
        Svg("0 0 8 8", absl::StrCat("<path d='M0 4H8L4 8' fill='none' "
                                    "stroke='currentColor' ",
                                    stroke, "/>")),
        16, 16);
    EXPECT_EQ(status.code(), absl::StatusCode::kInvalidArgument) << stroke;
  }
}

TEST(RasteriseIcon, ScalesStrokeWidthWithTheIcon) {
  const std::string svg = Svg(
      "0 0 10 10",
      "<path d='M1 5H9' fill='none' stroke='currentColor' stroke-width='2'/>");
  EXPECT_NEAR(Area(Render(svg, 30, 30)), 16.0 * 9, 0.3);
}

TEST(RasteriseIcon, PaintsLinearGradients) {
  const auto bitmap = Render(
      Svg("0 0 8 8",
          "<defs><linearGradient id='g' gradientUnits='userSpaceOnUse' x1='0' "
          "x2='8'><stop offset='0' stop-opacity='0' "
          "stop-color='currentColor'/><stop offset='1' stop-opacity='1' "
          "stop-color='currentColor'/></linearGradient></defs>"
          "<rect width='8' height='8' fill='url(#g)'/>"),
      8, 8);
  for (int x = 0; x < 8; ++x) {
    EXPECT_NEAR(At(bitmap, x, 3), 255 * (x + 0.5) / 8, 1.0) << x;
  }
}

TEST(RasteriseIcon, SupportsGradientUserSpaceUnitsAndSpread) {
  const std::string head =
      "<defs><linearGradient id='g' gradientUnits='userSpaceOnUse' x1='2' "
      "y1='0' x2='4' y2='0' spreadMethod='";
  const std::string tail =
      "'><stop offset='0' stop-opacity='0' stop-color='currentColor'/>"
      "<stop offset='1' stop-opacity='1' stop-color='currentColor'/>"
      "</linearGradient></defs><rect width='8' height='8' fill='url(#g)'/>";
  const auto pad = Render(Svg("0 0 8 8", head + "pad" + tail), 8, 8);
  EXPECT_EQ(At(pad, 0, 0), 0);
  EXPECT_EQ(At(pad, 7, 0), 255);
  EXPECT_NEAR(At(pad, 2, 0), 64, 1);
  EXPECT_NEAR(At(pad, 3, 0), 191, 1);
  const auto repeat = Render(Svg("0 0 8 8", head + "repeat" + tail), 8, 8);
  EXPECT_NEAR(At(repeat, 4, 0), 64, 1);
  EXPECT_NEAR(At(repeat, 1, 0), 191, 1);
  const auto reflect = Render(Svg("0 0 8 8", head + "reflect" + tail), 8, 8);
  EXPECT_NEAR(At(reflect, 4, 0), 191, 1);
  EXPECT_NEAR(At(reflect, 5, 0), 64, 1);
}

TEST(RasteriseIcon, PaintsRadialGradients) {
  const auto bitmap = Render(
      Svg("0 0 16 16",
          "<defs><radialGradient id='g'><stop offset='0' stop-opacity='1' "
          "stop-color='currentColor'/><stop offset='1' stop-opacity='0' "
          "stop-color='currentColor'/></radialGradient></defs>"
          "<rect width='16' height='16' fill='url(#g)'/>"),
      16, 16);
  EXPECT_GT(At(bitmap, 8, 8), 230);
  EXPECT_NEAR(At(bitmap, 8, 4), 255 * (1 - 3.5 / 8), 8);
  EXPECT_EQ(At(bitmap, 0, 0), 0);
  EXPECT_EQ(At(bitmap, 15, 15), 0);
  EXPECT_NEAR(At(bitmap, 4, 8), At(bitmap, 8, 4), 3);
}

TEST(RasteriseIcon, PaintsRadialGradientsWithAFocalPoint) {
  const auto bitmap = Render(
      Svg("0 0 16 16",
          "<defs><radialGradient id='g' fx='0.25' fy='0.5'><stop offset='0' "
          "stop-opacity='1' stop-color='currentColor'/><stop offset='1' "
          "stop-opacity='0' stop-color='currentColor'/></radialGradient>"
          "</defs><rect width='16' height='16' fill='url(#g)'/>"),
      16, 16);
  EXPECT_GT(At(bitmap, 4, 8), At(bitmap, 12, 8));
  EXPECT_GT(At(bitmap, 4, 8), 220);
}

TEST(RasteriseIcon, GradientsApplyToStrokesToo) {
  const auto bitmap = Render(
      Svg("0 0 8 4",
          "<defs><linearGradient id='g' gradientUnits='userSpaceOnUse' x1='0' "
          "x2='8'><stop offset='0' stop-opacity='0' "
          "stop-color='currentColor'/><stop offset='1' stop-opacity='1' "
          "stop-color='currentColor'/></linearGradient></defs>"
          "<path d='M0 2H8' fill='none' stroke='url(#g)' stroke-width='2'/>"),
      8, 4);
  EXPECT_LT(At(bitmap, 1, 1), At(bitmap, 6, 1));
  EXPECT_GT(At(bitmap, 6, 1), 150);
}

TEST(RasteriseIcon, ClipsToAUserSpaceShape) {
  const auto bitmap = Render(
      Svg("0 0 8 8",
          "<defs><clipPath id='c'><rect x='0' y='0' width='4' height='8'/>"
          "</clipPath></defs><rect width='8' height='8' clip-path='url(#c)'/>"),
      8, 8);
  EXPECT_EQ(At(bitmap, 3, 4), 255);
  EXPECT_EQ(At(bitmap, 4, 4), 0);
  EXPECT_EQ(Area(bitmap), 32.0);
}

TEST(RasteriseIcon, ClipsToTheBoundingBox) {
  const auto bitmap = Render(
      Svg("0 0 8 8",
          "<defs><clipPath id='c' clipPathUnits='objectBoundingBox'>"
          "<rect x='0' y='0' width='0.5' height='1'/></clipPath></defs>"
          "<rect x='2' y='0' width='4' height='8' clip-path='url(#c)'/>"),
      8, 8);
  EXPECT_EQ(At(bitmap, 2, 4), 255);
  EXPECT_EQ(At(bitmap, 3, 4), 255);
  EXPECT_EQ(At(bitmap, 4, 4), 0);
  EXPECT_EQ(Area(bitmap), 16.0);
}

TEST(RasteriseIcon, UnionsClipShapesAndIntersectsNestedClips) {
  const auto bitmap = Render(
      Svg("0 0 8 8",
          "<defs><clipPath id='inner'><rect width='8' height='4'/></clipPath>"
          "<clipPath id='c' clip-path='url(#inner)'>"
          "<rect x='0' y='0' width='2' height='8'/>"
          "<rect x='6' y='0' width='2' height='8'/></clipPath></defs>"
          "<rect width='8' height='8' clip-path='url(#c)'/>"),
      8, 8);
  EXPECT_EQ(At(bitmap, 1, 1), 255);
  EXPECT_EQ(At(bitmap, 7, 3), 255);
  EXPECT_EQ(At(bitmap, 1, 5), 0);
  EXPECT_EQ(At(bitmap, 4, 1), 0);
  EXPECT_EQ(Area(bitmap), 16.0);
}

TEST(RasteriseIcon, AppliesClipRule) {
  const std::string head = "<defs><clipPath id='c'><path clip-rule='";
  const std::string tail =
      "' d='M0 0H8V8H0Z M2 2H6V6H2Z'/></clipPath></defs>"
      "<rect width='8' height='8' clip-path='url(#c)'/>";
  EXPECT_EQ(At(Render(Svg("0 0 8 8", head + "evenodd" + tail), 8, 8), 4, 4), 0);
  EXPECT_EQ(At(Render(Svg("0 0 8 8", head + "nonzero" + tail), 8, 8), 4, 4),
            255);
}

TEST(RasteriseIcon, FadesGroupsAsOneLayer) {
  const auto bitmap = Render(Svg("0 0 8 4",
                                 "<g opacity='0.5'><rect width='6' height='4'/>"
                                 "<rect x='2' width='6' height='4'/></g>"),
                             8, 4);
  EXPECT_EQ(At(bitmap, 0, 1), 128);
  EXPECT_EQ(At(bitmap, 3, 1), 128);
  EXPECT_EQ(At(bitmap, 7, 1), 128);
}

TEST(RasteriseIcon, SeparateShapesBlendWithSourceOver) {
  const auto bitmap =
      Render(Svg("0 0 8 4",
                 "<rect width='6' height='4' opacity='0.5'/>"
                 "<rect x='2' width='6' height='4' opacity='0.5'/>"),
             8, 4);
  EXPECT_EQ(At(bitmap, 0, 1), 128);
  EXPECT_EQ(At(bitmap, 3, 1), 191);
}

TEST(RasteriseIcon, AppliesFillAndStrokeOpacity) {
  const auto bitmap = Render(
      Svg("0 0 10 10",
          "<rect x='2' y='2' width='6' height='6' fill-opacity='0.5' "
          "stroke='currentColor' stroke-opacity='0.25' stroke-width='2'/>"),
      10, 10);
  EXPECT_EQ(At(bitmap, 5, 5), 128);
  EXPECT_EQ(At(bitmap, 1, 5), 64);
  EXPECT_EQ(At(bitmap, 2, 5), 159);
}

TEST(RasteriseIcon, InheritsPresentationFromGroups) {
  const auto bitmap =
      Render(Svg("0 0 10 10",
                 "<g fill='none' stroke='currentColor' stroke-width='2'>"
                 "<path d='M1 5H9'/></g>"),
             10, 10);
  EXPECT_NEAR(Area(bitmap), 16.0, 0.05);
}

TEST(RasteriseIcon, ShapesDrawnFromPrimitives) {
  const auto bitmap =
      Render(Svg("0 0 24 24",
                 "<rect x='2' y='2' width='8' height='8' rx='2'/>"
                 "<ellipse cx='16' cy='16' rx='4' ry='6'/>"
                 "<polygon points='14 2 22 2 18 10'/>"
                 "<line x1='2' y1='14' x2='8' y2='20' stroke='currentColor' "
                 "stroke-width='2'/>"),
             48, 48);
  EXPECT_GT(Area(bitmap), 400.0);
  EXPECT_EQ(At(bitmap, 8, 8), 255);
  EXPECT_EQ(At(bitmap, 32, 32), 255);
  EXPECT_EQ(At(bitmap, 4, 4), 0);
}

TEST(RasteriseIcon, FollowsAHugeCurveWithinTheFlatnessTolerance) {
  const auto bitmap =
      Render(Svg("499488 749000 1024 1024",
                 "<path d='M0 0C0 1000000 1000000 1000000 1000000 0Z'/>"),
             1024, 1024);
  EXPECT_EQ(At(bitmap, 0, 997), 255);
}

TEST(RasteriseIcon, StrokesASegmentOfSubnormalLength) {
  const auto bitmap =
      Render(Svg("0 0 8 8",
                 "<path d='M0 0L1e-320 0' fill='none' stroke='currentColor' "
                 "stroke-width='4' stroke-linecap='round'/>"),
             8, 8);
  EXPECT_EQ(At(bitmap, 0, 0), 255);
  EXPECT_EQ(At(bitmap, 4, 4), 0);
}

TEST(RasteriseIcon, RejectsGradientCoordinatesThatWouldOverflow) {
  const auto status = RenderStatus(
      Svg("0 0 8 8",
          "<linearGradient id='g' gradientUnits='userSpaceOnUse' x1='-1e200' "
          "x2='1e200'><stop offset='0' stop-opacity='0'/><stop offset='1'/>"
          "</linearGradient><rect width='8' height='8' fill='url(#g)'/>"),
      8, 8);
  EXPECT_EQ(status.code(), absl::StatusCode::kInvalidArgument);
}

TEST(RasteriseIcon, ResolvesANestedClipInTheReferencingCoordinates) {
  const auto bitmap = Render(
      Svg("0 0 8 8",
          "<clipPath id='inner'><rect width='0.5' height='8'/></clipPath>"
          "<clipPath id='outer' clipPathUnits='objectBoundingBox'>"
          "<rect width='1' height='1' clip-path='url(#inner)'/></clipPath>"
          "<rect x='2' width='4' height='8' clip-path='url(#outer)'/>"),
      16, 16);
  EXPECT_EQ(At(bitmap, 4, 8), 255);
  EXPECT_EQ(At(bitmap, 7, 8), 255);
  EXPECT_EQ(At(bitmap, 8, 8), 0);
  EXPECT_EQ(At(bitmap, 11, 8), 0);
}

TEST(RasteriseIcon, RejectsBadSizes) {
  const std::string svg = Svg("0 0 4 4", "<rect width='4' height='4'/>");
  EXPECT_EQ(RenderStatus(svg, 0, 4).code(), absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(RenderStatus(svg, 4, -1).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(RenderStatus(svg, kMaxRasterDimension + 1, 4).code(),
            absl::StatusCode::kInvalidArgument);
}

TEST(RasteriseIcon, RejectsGeometryOutsideTheCoordinateRange) {
  const auto status =
      RenderStatus(Svg("0 0 4 4", "<path d='M0 0H1e300V4Z'/>"), 8, 8);
  EXPECT_EQ(status.code(), absl::StatusCode::kInvalidArgument);
}

TEST(RasteriseIcon, RejectsNestingBeyondTheLimit) {
  std::string body;
  for (int i = 0; i < 200; ++i) {
    absl::StrAppend(&body, "<g>");
  }
  body += "<rect width='4' height='4'/>";
  for (int i = 0; i < 200; ++i) {
    body += "</g>";
  }
  EXPECT_EQ(RenderStatus(Svg("0 0 4 4", body), 8, 8).code(),
            absl::StatusCode::kResourceExhausted);
}

TEST(RasteriseIcon, SkipsDefinitionsAndEmptyShapes) {
  const auto bitmap =
      Render(Svg("0 0 4 4",
                 "<defs><rect width='4' height='4'/></defs><path d='M1 1'/>"
                 "<rect width='0' height='4'/>"),
             4, 4);
  EXPECT_EQ(Area(bitmap), 0.0);
}

TEST(RasteriseIcon, RendersEveryDefaultIconAtEachScale) {
  for (const DefaultIcon& icon : EmbeddedIcons()) {
    const auto parsed = ReadSvgIcon(icon.svg);
    ASSERT_TRUE(parsed.ok()) << icon.name << ": " << parsed.status();
    double base = 0;
    for (const int scale : {1, 2, 3}) {
      const auto bitmap = RasteriseIcon(*parsed, 24 * scale, 24 * scale);
      ASSERT_TRUE(bitmap.ok()) << icon.name << ": " << bitmap.status();
      const double area = Area(*bitmap);
      if (scale == 1) {
        base = area;
        EXPECT_GT(base, 4.0) << icon.name;
      } else {
        const double expected = base * scale * scale;
        EXPECT_NEAR(area, expected, (expected * 0.04) + 1) << icon.name;
      }
    }
  }
}

constexpr int kCanvas = 64;

struct Point {
  double x = 0;
  double y = 0;
};

class Sequence {
 public:
  explicit Sequence(std::uint32_t seed) : engine_(seed) {}

  double Next(double low, double high) {
    const auto sample = static_cast<double>(engine_());
    return low + ((high - low) * (sample / 4294967296.0));
  }

 private:
  std::mt19937 engine_;
};

std::vector<Point> Wander(Sequence& sequence) {
  std::vector<Point> points = {
      {.x = sequence.Next(24, 40), .y = sequence.Next(24, 40)}};
  const double reach = sequence.Next(0.2, 1) > 0.6 ? 10 : 1.5;
  for (int i = 0; i < 24; ++i) {
    const Point last = points.back();
    points.push_back(
        {.x = std::clamp(last.x + sequence.Next(-reach, reach), 16.0, 48.0),
         .y = std::clamp(last.y + sequence.Next(-reach, reach), 16.0, 48.0)});
  }
  return points;
}

std::string Stroked(const std::vector<Point>& points, bool closed, double width,
                    std::string_view join) {
  std::string path;
  for (const Point point : points) {
    absl::StrAppend(&path, path.empty() ? "M" : "L", point.x, " ", point.y);
  }
  return Svg("0 0 64 64",
             absl::StrCat("<path fill='none' stroke='currentColor' "
                          "stroke-linecap='round' stroke-width='",
                          width, "' stroke-linejoin='", join, "' d='", path,
                          closed ? "Z" : "", "'/>"));
}

struct Nearest {
  double line = std::numeric_limits<double>::infinity();
  bool in_body = false;
};

Nearest Measure(const std::vector<Point>& points, bool closed, Point at,
                double half, double margin) {
  Nearest nearest;
  const size_t segments = closed ? points.size() : points.size() - 1;
  for (size_t i = 0; i < segments; ++i) {
    const Point a = points[i];
    const Point b = points[(i + 1) % points.size()];
    const double length = std::hypot(b.x - a.x, b.y - a.y);
    if (length == 0) {
      continue;
    }
    const Point d = {.x = (b.x - a.x) / length, .y = (b.y - a.y) / length};
    const double along = ((at.x - a.x) * d.x) + ((at.y - a.y) * d.y);
    const double across = std::abs(((at.x - a.x) * d.y) - ((at.y - a.y) * d.x));
    const double t = std::clamp(along, 0.0, length);
    nearest.line = std::min(nearest.line, std::hypot(at.x - a.x - (d.x * t),
                                                     at.y - a.y - (d.y * t)));
    nearest.in_body =
        nearest.in_body || (along >= margin && along <= length - margin &&
                            across <= half - margin);
  }
  return nearest;
}

constexpr double kPixelReach = 0.75;

TEST(RasteriseIcon, RoundStrokesCoverExactlyThePointsNearTheirLine) {
  Sequence sequence(1757);
  for (int sample = 0; sample < 60; ++sample) {
    const std::vector<Point> points = Wander(sequence);
    const bool closed = sample % 2 == 0;
    const double half = sequence.Next(1, 7);
    const auto bitmap =
        Render(Stroked(points, closed, 2 * half, "round"), kCanvas, kCanvas);
    ASSERT_EQ(bitmap.pixels.size(), size_t{kCanvas} * kCanvas);
    int holes = 0;
    int strays = 0;
    for (int y = 0; y < kCanvas; ++y) {
      for (int x = 0; x < kCanvas; ++x) {
        const double distance =
            Measure(points, closed, {.x = x + 0.5, .y = y + 0.5}, half, 0).line;
        const bool hole =
            distance <= half - kPixelReach && At(bitmap, x, y) != 255;
        const bool stray =
            distance >= half + kPixelReach && At(bitmap, x, y) != 0;
        holes += hole ? 1 : 0;
        strays += stray ? 1 : 0;
      }
    }
    EXPECT_EQ(holes, 0) << "sample " << sample;
    EXPECT_EQ(strays, 0) << "sample " << sample;
  }
}

TEST(RasteriseIcon, AngledJoinsLeaveNoHolesInAnySegment) {
  Sequence sequence(1884);
  for (int sample = 0; sample < 60; ++sample) {
    const std::vector<Point> points = Wander(sequence);
    const bool closed = sample % 2 == 0;
    const double half = sequence.Next(1, 7);
    const std::string_view join = sample % 4 < 2 ? "miter" : "bevel";
    const auto bitmap =
        Render(Stroked(points, closed, 2 * half, join), kCanvas, kCanvas);
    ASSERT_EQ(bitmap.pixels.size(), size_t{kCanvas} * kCanvas);
    int holes = 0;
    int strays = 0;
    for (int y = 0; y < kCanvas; ++y) {
      for (int x = 0; x < kCanvas; ++x) {
        const Nearest nearest = Measure(
            points, closed, {.x = x + 0.5, .y = y + 0.5}, half, kPixelReach);
        const bool hole = nearest.in_body && At(bitmap, x, y) != 255;
        const bool stray =
            nearest.line >= (4 * half) + kPixelReach && At(bitmap, x, y) != 0;
        holes += hole ? 1 : 0;
        strays += stray ? 1 : 0;
      }
    }
    EXPECT_EQ(holes, 0) << "sample " << sample;
    EXPECT_EQ(strays, 0) << "sample " << sample;
  }
}

constexpr int kRingPoints = 101;
constexpr int kRingSize = 32;
constexpr int kSamples = 16;

int Winding(const std::vector<Point>& ring, Point at) {
  int winding = 0;
  for (size_t i = 0; i < ring.size(); ++i) {
    const Point a = ring[i];
    const Point b = ring[(i + 1) % ring.size()];
    if ((a.y <= at.y) == (b.y <= at.y)) {
      continue;
    }
    if (a.x + ((at.y - a.y) * (b.x - a.x) / (b.y - a.y)) > at.x) {
      winding += a.y < b.y ? 1 : -1;
    }
  }
  return winding;
}

double Sampled(const std::vector<Point>& ring, std::string_view rule, int x,
               int y) {
  int inside = 0;
  for (int row = 0; row < kSamples; ++row) {
    for (int column = 0; column < kSamples; ++column) {
      const int winding = Winding(ring, {.x = x + ((column + 0.5) / kSamples),
                                         .y = y + ((row + 0.5) / kSamples)});
      const bool filled = rule == "nonzero" ? winding != 0 : (winding & 1) != 0;
      inside += filled ? 1 : 0;
    }
  }
  return inside * 255.0 / (kSamples * kSamples);
}

void ExpectWindingFill(const std::vector<Point>& ring) {
  std::string path;
  for (const Point point : ring) {
    absl::StrAppend(&path, path.empty() ? "M" : "L", point.x, " ", point.y);
  }
  for (const std::string_view rule : {"nonzero", "evenodd"}) {
    const auto bitmap = Render(
        Svg("0 0 32 32",
            absl::StrCat("<path fill-rule='", rule, "' d='", path, "Z'/>")),
        kRingSize, kRingSize);
    ASSERT_EQ(bitmap.pixels.size(), size_t{kRingSize} * kRingSize);
    for (int y = 0; y < kRingSize; ++y) {
      for (int x = 0; x < kRingSize; ++x) {
        EXPECT_NEAR(At(bitmap, x, y), Sampled(ring, rule, x, y), 24)
            << rule << " at " << x << "," << y;
      }
    }
  }
}

TEST(RasteriseIcon, FillsASelfCrossingStarByItsWinding) {
  std::vector<Point> ring;
  for (int i = 0; i < kRingPoints; ++i) {
    const double angle =
        2 * std::numbers::pi * ((i * 47) % kRingPoints) / kRingPoints;
    ring.push_back(
        {.x = 16 + (15 * std::cos(angle)), .y = 16 + (15 * std::sin(angle))});
  }
  ExpectWindingFill(ring);
}

TEST(RasteriseIcon, FillsManyCrossingEdgesThatStartTogether) {
  Sequence sequence(2025);
  std::vector<Point> ring;
  for (int i = 0; i + 1 < kRingPoints; ++i) {
    ring.push_back({.x = sequence.Next(1, 31), .y = i % 2 == 0 ? 1.0 : 31.0});
  }
  ExpectWindingFill(ring);
}

TEST(RasteriseIcon, IsDeterministic) {
  const std::string svg =
      Svg("0 0 24 24",
          "<circle cx='12' cy='12' r='8' fill='none' stroke='currentColor' "
          "stroke-width='3' stroke-dasharray='5 2' stroke-linecap='round'/>");
  EXPECT_EQ(Render(svg, 48, 48).pixels, Render(svg, 48, 48).pixels);
}

}
}
