#include "umbra/text/caption_avoidance.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <ranges>
#include <span>
#include <tuple>
#include <vector>

#include "umbra/text/caption_layout.h"

namespace umbra::text {
namespace {

constexpr double kDurationMs = 135;
constexpr double kRelaxHoldMs = 100;
constexpr float kDeadZone = 1;

bool Painted(CaptionRect rect) {
  return rect.width > 0 && rect.height > 0 && std::isfinite(rect.x) &&
         std::isfinite(rect.y) && std::isfinite(rect.width) &&
         std::isfinite(rect.height);
}

CaptionRect Inside(CaptionRect rect, CaptionRect safe) {
  rect.x = std::clamp(rect.x, safe.x,
                      safe.x + std::max(0.0F, safe.width - rect.width));
  rect.y = std::clamp(rect.y, safe.y,
                      safe.y + std::max(0.0F, safe.height - rect.height));
  return rect;
}

bool IntersectsX(CaptionRect rect, CaptionRect obstacle) {
  return rect.x > obstacle.x - rect.width &&
         rect.x < obstacle.x + obstacle.width;
}

bool Clear(CaptionRect rect, std::span<const CaptionRect> occupied) {
  return std::ranges::none_of(occupied, [rect](CaptionRect obstacle) {
    return Painted(obstacle) && IntersectsX(rect, obstacle) &&
           rect.y > obstacle.y - rect.height &&
           rect.y < obstacle.y + obstacle.height;
  });
}

}

CaptionRect AvoidCaptionUi(CaptionRect home, CaptionRect safe,
                           std::span<const CaptionRect> occupied) {
  if (!Painted(home) || !Painted(safe)) {
    return home;
  }
  home = Inside(home, safe);
  if (Clear(home, occupied) || home.width > safe.width ||
      home.height > safe.height) {
    return home;
  }
  const float right = safe.x + (safe.width - home.width);
  const float bottom = safe.y + (safe.height - home.height);
  std::vector<float> columns{home.x, safe.x, right};
  std::vector<CaptionRect> obstacles;
  for (const auto obstacle : occupied) {
    if (Painted(obstacle)) {
      obstacles.push_back(obstacle);
      columns.push_back(std::clamp(obstacle.x - home.width, safe.x, right));
      columns.push_back(std::clamp(obstacle.x + obstacle.width, safe.x, right));
    }
  }
  std::ranges::sort(columns);
  const auto duplicates = std::ranges::unique(columns);
  columns.erase(duplicates.begin(), duplicates.end());
  std::ranges::sort(obstacles, {}, &CaptionRect::y);

  CaptionRect best = home;
  double best_distance = std::numeric_limits<double>::infinity();
  auto consider = [&](float x, float y) {
    const double dx = static_cast<double>(x) - home.x;
    const double dy = static_cast<double>(y) - home.y;
    const double distance = (dx * dx) + (dy * dy);
    if (std::tie(distance, y, x) < std::tie(best_distance, best.y, best.x)) {
      best_distance = distance;
      best.x = x;
      best.y = y;
    }
  };
  for (const float x : columns) {
    CaptionRect column = home;
    column.x = x;
    float low = safe.y;
    for (const auto obstacle : obstacles) {
      if (!IntersectsX(column, obstacle)) {
        continue;
      }
      const float high = std::min(bottom, obstacle.y - home.height);
      if (low <= high) {
        consider(x, std::clamp(home.y, low, high));
      }
      low = std::max(low, obstacle.y + obstacle.height);
      if (low > bottom) {
        break;
      }
    }
    if (low <= bottom) {
      consider(x, std::clamp(home.y, low, bottom));
    }
  }
  return best;
}

CaptionMotion::Offset CaptionMotion::Sample(double now_ms) const {
  const double remaining =
      1 - std::clamp((now_ms - started_ms_) / kDurationMs, 0.0, 1.0);
  const auto progress =
      static_cast<float>(1 - (remaining * remaining * remaining));
  return {.x = std::lerp(start_.x, target_.x, progress),
          .y = std::lerp(start_.y, target_.y, progress)};
}

CaptionRect CaptionMotion::Target(CaptionRect home, CaptionRect safe) const {
  home = Inside(home, safe);
  home.x += target_.x;
  home.y += target_.y;
  return Inside(home, safe);
}

bool CaptionMotion::Active(double now_ms) const {
  return relaxing_since_ms_.has_value() ||
         (start_ != target_ && now_ms < started_ms_ + kDurationMs);
}

CaptionRect CaptionMotion::Update(CaptionRect home, CaptionRect safe,
                                  std::span<const CaptionRect> occupied,
                                  double now_ms, bool reduced_motion) {
  if (!Painted(home) || !Painted(safe)) {
    *this = {};
    return home;
  }
  home = Inside(home, safe);
  const auto placement = AvoidCaptionUi(home, safe, occupied);
  Offset next{.x = placement.x - home.x, .y = placement.y - home.y};
  CaptionRect previous = home;
  previous.x += target_.x;
  previous.y += target_.y;
  const bool keep_previous = initialised_ &&
                             Inside(previous, safe) == previous &&
                             Clear(previous, occupied);
  bool relaxing = false;
  if (keep_previous && next != target_) {
    if (next != Offset{} &&
        std::hypot(next.x - target_.x, next.y - target_.y) <= kDeadZone) {
      next = target_;
    } else {
      relaxing = true;
    }
  }
  if (relaxing) {
    if (!relaxing_since_ms_) {
      relaxing_since_ms_ = now_ms;
    }
    if (now_ms - *relaxing_since_ms_ < kRelaxHoldMs) {
      next = target_;
    }
  } else {
    relaxing_since_ms_.reset();
  }
  if (!initialised_ || reduced_motion) {
    start_ = next;
    target_ = next;
    initialised_ = true;
  } else if (next != target_) {
    start_ = Sample(now_ms);
    target_ = next;
    started_ms_ = now_ms;
  }
  const auto offset = Sample(now_ms);
  home.x += offset.x;
  home.y += offset.y;
  return Inside(home, safe);
}

}
