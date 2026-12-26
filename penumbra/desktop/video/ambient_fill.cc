#include "penumbra/desktop/video/ambient_fill.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <utility>

#include "penumbra/desktop/video/ambient_filter.h"
#include "penumbra/desktop/video/overlay_frame.h"
#include "penumbra/desktop/video/video_geometry.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"

namespace penumbra::desktop {
namespace {

constexpr float kBitmapKind = 3.0F;
constexpr int64_t kMicrosecondsPerSecond = 1'000'000;
constexpr int64_t kMostFramesMissed = 5;

int64_t SteadyNowNs() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

OverlayVertex Corner(float x, float y) {
  return OverlayVertex{.x = x,
                       .y = y,
                       .u = x,
                       .v = y,
                       .red = 1.0F,
                       .green = 1.0F,
                       .blue = 1.0F,
                       .alpha = 1.0F,
                       .half_width = 0.0F,
                       .half_height = 0.0F,
                       .radius = 0.0F,
                       .border_width = 0.0F,
                       .border_red = 0.0F,
                       .border_green = 0.0F,
                       .border_blue = 0.0F,
                       .border_alpha = 0.0F,
                       .local_x = 0.0F,
                       .local_y = 0.0F,
                       .kind = kBitmapKind};
}

}

PixelSize AmbientWorkingSize(PixelSize box) {
  if (box.width <= 0 || box.height <= 0) {
    return PixelSize{};
  }
  const int64_t divisor = std::max({box.width, box.height, kAmbientMaxEdge});
  const auto scale = [divisor](int32_t side) {
    return static_cast<int32_t>(std::max<int64_t>(
        1, static_cast<int64_t>(side) * kAmbientMaxEdge / divisor));
  };
  return PixelSize{.width = scale(box.width), .height = scale(box.height)};
}

bool LeavesFillExposed(const PixelRect& picture, const PixelRect& box) {
  const auto right = [](const PixelRect& rect) {
    return static_cast<int64_t>(rect.x) + rect.width;
  };
  const auto bottom = [](const PixelRect& rect) {
    return static_cast<int64_t>(rect.y) + rect.height;
  };
  return picture.x > box.x || picture.y > box.y ||
         right(picture) < right(box) || bottom(picture) < bottom(box);
}

std::array<OverlayVertex, kAmbientQuadVertexCount> AmbientQuad() {
  return {Corner(0.0F, 0.0F), Corner(1.0F, 0.0F), Corner(0.0F, 1.0F),
          Corner(1.0F, 0.0F), Corner(1.0F, 1.0F), Corner(0.0F, 1.0F)};
}

VideoPlacement PlaceAmbientSample(PixelSize frame, Rational sample_aspect_ratio,
                                  PixelSize box, PixelSize working) {
  if (box.width <= 0 || box.height <= 0 || working.width <= 0 ||
      working.height <= 0) {
    return VideoPlacement{};
  }
  const VideoPlacement cover = PlaceVideoInTarget(
      frame, box, sample_aspect_ratio, std::nullopt, VideoFit::kCover);
  const auto scale = [](int32_t value, int32_t from, int32_t to) {
    return static_cast<int32_t>(
        std::llround(static_cast<double>(value) * to / from));
  };
  const PixelRect picture{
      .x = scale(cover.picture.x, box.width, working.width),
      .y = scale(cover.picture.y, box.height, working.height),
      .width =
          std::max(1, scale(cover.picture.width, box.width, working.width)),
      .height =
          std::max(1, scale(cover.picture.height, box.height, working.height))};
  return VideoPlacement{.picture = picture,
                        .visible = IntersectPixelRects(
                            picture, PixelRect{.x = 0,
                                               .y = 0,
                                               .width = working.width,
                                               .height = working.height})};
}

AmbientBox FindAmbientBox(PixelSize frame, Rational sample_aspect_ratio,
                          PixelSize target,
                          const std::optional<PixelRect>& bounds,
                          VideoFit fit) {
  const PixelRect box = bounds.value_or(PixelRect{
      .x = 0, .y = 0, .width = target.width, .height = target.height});
  const VideoPlacement placement =
      PlaceVideoInTarget(frame, target, sample_aspect_ratio, bounds, fit);
  AmbientBox result{.box = box, .exposed = PixelSize{}};
  if (LeavesFillExposed(placement.visible, box)) {
    result.exposed = PixelSize{.width = box.width, .height = box.height};
  }
  return result;
}

bool PlatformProfileSavesPower(const std::filesystem::path& profile) {
  std::ifstream input(profile);
  std::string name;
  return static_cast<bool>(input >> name) && name == "low-power";
}

AmbientFill::AmbientFill(AmbientFillOptions options)
    : options_(std::move(options)) {
  if (!options_.conditions) {
    options_.conditions = [] { return AmbientConditions{}; };
  }
  if (!options_.clock_ns) {
    options_.clock_ns = SteadyNowNs;
  }
}

AmbientConditions AmbientFill::Conditions() const {
  return options_.conditions();
}

AmbientPlan AmbientFill::Advance(const AmbientPresentation& presentation) {
  if (presentation.source != source_) {
    Discard();
    source_ = presentation.source;
    disabled_ = false;
    protected_ = false;
  }
  protected_ = protected_ || presentation.protected_content;
  const PixelSize working = AmbientWorkingSize(presentation.box);
  if (!presentation.requested || disabled_ || protected_ ||
      working.width == 0 || options_.conditions().Any()) {
    Discard();
    return {};
  }
  if (working != working_) {
    Discard();
    working_ = working;
  }
  if (MissedFrame(presentation)) {
    Disable();
    return {};
  }
  if (presentation.filter != filter_ ||
      (FiltersAmbient(filter_) && presentation.colour != colour_)) {
    filter_ = presentation.filter;
    colour_ = presentation.colour;
    stale_ = true;
  }
  if (presentation.new_frame) {
    stale_ = true;
    media_time_ = presentation.media_time;
  }
  const int64_t now = options_.clock_ns();
  AmbientPlan plan;
  plan.working = working;
  const int64_t duration =
      older_.has_value() ? kAmbientCrossFadeNs : kAmbientFadeInNs;
  const bool fading = newest_.has_value() && now - fade_ns_ < duration;
  if (!newest_.has_value()) {
    newest_ = 0;
    plan.sample = newest_;
  } else if (stale_ && !fading &&
             now - sampled_ns_ >= kAmbientSampleIntervalNs) {
    older_ = newest_;
    newest_ = (*newest_ + 1) % kAmbientSlotCount;
    plan.sample = newest_;
  }
  if (plan.sample.has_value()) {
    stale_ = false;
    sampled_ns_ = now;
    fade_ns_ = now;
  }
  const int64_t fade =
      older_.has_value() ? kAmbientCrossFadeNs : kAmbientFadeInNs;
  plan.over_opacity =
      std::clamp(static_cast<float>(now - fade_ns_) / static_cast<float>(fade),
                 0.0F, 1.0F);
  if (plan.over_opacity >= 1.0F && older_.has_value()) {
    older_.reset();
    fade_ns_ = now - kAmbientFadeInNs;
  }
  plan.under = older_;
  plan.over = newest_;
  plan.pending = stale_ || plan.over_opacity < 1.0F;
  return plan;
}

void AmbientFill::Disable() {
  disabled_ = true;
  Discard();
}

void AmbientFill::Restyle() {
  if (newest_.has_value()) {
    stale_ = true;
  }
}

bool AmbientFill::MissedFrame(const AmbientPresentation& presentation) const {
  const Rational& rate = presentation.content_frame_rate;
  if (!newest_.has_value() || !presentation.new_frame || !rate.is_positive() ||
      !media_time_.is_finite() || !presentation.media_time.is_finite()) {
    return false;
  }
  const int64_t interval =
      kMicrosecondsPerSecond * rate.denominator() / rate.numerator();
  const int64_t gap = (presentation.media_time - media_time_).InMicroseconds();
  return gap > interval + (interval / 2) && gap <= interval * kMostFramesMissed;
}

void AmbientFill::Discard() {
  older_.reset();
  newest_.reset();
  stale_ = false;
  working_ = PixelSize{};
  media_time_ = MediaTime::Unknown();
}

}
