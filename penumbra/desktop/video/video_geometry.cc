#include "penumbra/desktop/video/video_geometry.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <numeric>
#include <optional>

#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/stream_info.h"

namespace penumbra::desktop {
namespace {

constexpr int64_t kMaxDimension = std::numeric_limits<int32_t>::max();
constexpr int64_t kMaxSampleAspectTerm = std::numeric_limits<int32_t>::max();
constexpr double kMaxCoveredDimension = 32768.0;

}

std::optional<DisplayAspect> ComputeDisplayAspect(
    PixelSize visible, Rational sample_aspect_ratio) {
  if (visible.width <= 0 || visible.height <= 0 ||
      !sample_aspect_ratio.is_positive() ||
      sample_aspect_ratio.numerator() > kMaxSampleAspectTerm ||
      sample_aspect_ratio.denominator() > kMaxSampleAspectTerm) {
    return std::nullopt;
  }
  const int64_t numerator =
      static_cast<int64_t>(visible.width) * sample_aspect_ratio.numerator();
  const int64_t denominator =
      static_cast<int64_t>(visible.height) * sample_aspect_ratio.denominator();
  const int64_t divisor = std::gcd(numerator, denominator);
  return DisplayAspect{.numerator = numerator / divisor,
                       .denominator = denominator / divisor};
}

PixelRect FitInside(PixelRect bounds, DisplayAspect aspect) {
  if (bounds.width <= 0 || bounds.height <= 0 || aspect.numerator <= 0 ||
      aspect.denominator <= 0) {
    return PixelRect{.x = bounds.x, .y = bounds.y, .width = 0, .height = 0};
  }
  const double ratio = static_cast<double>(aspect.numerator) /
                       static_cast<double>(aspect.denominator);
  double width = bounds.width;
  double height = bounds.height;
  if (width / height <= ratio) {
    height = width / ratio;
  } else {
    width = height * ratio;
  }
  const int32_t fitted_width = static_cast<int32_t>(
      std::clamp<double>(std::round(width), 1.0, bounds.width));
  const int32_t fitted_height = static_cast<int32_t>(
      std::clamp<double>(std::round(height), 1.0, bounds.height));
  return PixelRect{.x = bounds.x + ((bounds.width - fitted_width) / 2),
                   .y = bounds.y + ((bounds.height - fitted_height) / 2),
                   .width = fitted_width,
                   .height = fitted_height};
}

PixelRect CoverInside(PixelRect bounds, DisplayAspect aspect) {
  if (bounds.width <= 0 || bounds.height <= 0 || aspect.numerator <= 0 ||
      aspect.denominator <= 0) {
    return PixelRect{.x = bounds.x, .y = bounds.y, .width = 0, .height = 0};
  }
  const double ratio = static_cast<double>(aspect.numerator) /
                       static_cast<double>(aspect.denominator);
  double width = bounds.width;
  double height = bounds.height;
  if (width / height >= ratio) {
    height = width / ratio;
  } else {
    width = height * ratio;
  }
  const auto covered_width = static_cast<int32_t>(
      std::clamp<double>(std::round(width), static_cast<double>(bounds.width),
                         std::max<double>(kMaxCoveredDimension, bounds.width)));
  const auto covered_height = static_cast<int32_t>(std::clamp<double>(
      std::round(height), static_cast<double>(bounds.height),
      std::max<double>(kMaxCoveredDimension, bounds.height)));
  return PixelRect{
      .x = bounds.x +
           static_cast<int32_t>(std::floor(
               static_cast<double>(bounds.width - covered_width) / 2.0)),
      .y = bounds.y +
           static_cast<int32_t>(std::floor(
               static_cast<double>(bounds.height - covered_height) / 2.0)),
      .width = covered_width,
      .height = covered_height};
}

PixelRect IntersectPixelRects(PixelRect first, PixelRect second) {
  const int64_t left = std::max<int64_t>(first.x, second.x);
  const int64_t top = std::max<int64_t>(first.y, second.y);
  const int64_t right =
      std::min<int64_t>(static_cast<int64_t>(first.x) + first.width,
                        static_cast<int64_t>(second.x) + second.width);
  const int64_t bottom =
      std::min<int64_t>(static_cast<int64_t>(first.y) + first.height,
                        static_cast<int64_t>(second.y) + second.height);
  if (right <= left || bottom <= top) {
    return PixelRect{.x = static_cast<int32_t>(left),
                     .y = static_cast<int32_t>(top),
                     .width = 0,
                     .height = 0};
  }
  return PixelRect{.x = static_cast<int32_t>(left),
                   .y = static_cast<int32_t>(top),
                   .width = static_cast<int32_t>(right - left),
                   .height = static_cast<int32_t>(bottom - top)};
}

VideoPlacement PlaceVideoInTarget(PixelSize frame_size, PixelSize target,
                                  Rational sample_aspect_ratio,
                                  const std::optional<PixelRect>& bounds,
                                  VideoFit fit) {
  if (fit == VideoFit::kContain) {
    const PixelRect picture =
        FitVideoInTarget(frame_size, target, sample_aspect_ratio, bounds);
    return VideoPlacement{.picture = picture, .visible = picture};
  }
  const PixelRect area = bounds.value_or(PixelRect{
      .x = 0, .y = 0, .width = target.width, .height = target.height});
  PixelRect picture = area;
  if (fit == VideoFit::kCover) {
    const DisplayAspect fallback{.numerator = frame_size.width,
                                 .denominator = frame_size.height};
    picture =
        CoverInside(area, ComputeDisplayAspect(frame_size, sample_aspect_ratio)
                              .value_or(fallback));
  } else if (area.width <= 0 || area.height <= 0) {
    picture = PixelRect{.x = area.x, .y = area.y, .width = 0, .height = 0};
  }
  return VideoPlacement{.picture = picture,
                        .visible = IntersectPixelRects(picture, area)};
}

PixelRect FitVideoInTarget(PixelSize frame_size, PixelSize target,
                           Rational sample_aspect_ratio,
                           const std::optional<PixelRect>& bounds) {
  const PixelRect area = bounds.value_or(PixelRect{
      .x = 0, .y = 0, .width = target.width, .height = target.height});
  const DisplayAspect fallback{.numerator = frame_size.width,
                               .denominator = frame_size.height};
  return FitInside(
      area,
      ComputeDisplayAspect(frame_size, sample_aspect_ratio).value_or(fallback));
}

PictureShape OrientPicture(PixelSize frame_size, Rational sample_aspect_ratio,
                           VideoRotation rotation) {
  if (!SwapsAxes(rotation)) {
    return PictureShape{.size = frame_size,
                        .sample_aspect_ratio = sample_aspect_ratio};
  }
  const Rational turned =
      sample_aspect_ratio.is_positive()
          ? Rational::Create(sample_aspect_ratio.denominator(),
                             sample_aspect_ratio.numerator())
                .value_or(sample_aspect_ratio)
          : sample_aspect_ratio;
  return PictureShape{
      .size = PixelSize{.width = frame_size.height, .height = frame_size.width},
      .sample_aspect_ratio = turned};
}

PixelSize ScaleToPixels(PixelSize logical, float pixel_density) {
  if (!(pixel_density > 0.0F) || logical.width <= 0 || logical.height <= 0) {
    return PixelSize{};
  }
  const auto scale = [pixel_density](int32_t value) {
    const double scaled = std::round(static_cast<double>(value) *
                                     static_cast<double>(pixel_density));
    return static_cast<int32_t>(
        std::clamp<double>(scaled, 1.0, static_cast<double>(kMaxDimension)));
  };
  return PixelSize{.width = scale(logical.width),
                   .height = scale(logical.height)};
}

}
