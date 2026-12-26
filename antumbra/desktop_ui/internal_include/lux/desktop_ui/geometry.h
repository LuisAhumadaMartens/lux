#ifndef LUX_DESKTOP_UI_GEOMETRY_H_
#define LUX_DESKTOP_UI_GEOMETRY_H_

#include <algorithm>
#include <cmath>

namespace lux::desktop_ui {

struct CubicBezier {
  double x1 = 0;
  double y1 = 0;
  double x2 = 1;
  double y2 = 1;
};

struct Point {
  constexpr Point() = default;
  constexpr Point(float px, float py) : x(px), y(py) {}
  float x = 0;
  float y = 0;
  friend bool operator==(const Point&, const Point&) = default;
};

struct Size {
  constexpr Size() = default;
  constexpr Size(float w, float h) : width(w), height(h) {}
  float width = 0;
  float height = 0;
  friend bool operator==(const Size&, const Size&) = default;
};

struct Rect {
  constexpr Rect() = default;
  constexpr Rect(float rx, float ry, float w, float h)
      : x(rx), y(ry), width(w), height(h) {}
  float x = 0;
  float y = 0;
  float width = 0;
  float height = 0;

  [[nodiscard]] float Right() const { return x + width; }
  [[nodiscard]] float FromStart(float offset, float span, bool rtl) const {
    return rtl ? Right() - offset - span : x + offset;
  }
  [[nodiscard]] float Bottom() const { return y + height; }
  [[nodiscard]] Point Centre() const {
    return Point{x + (width / 2), y + (height / 2)};
  }
  [[nodiscard]] bool Empty() const { return width <= 0 || height <= 0; }
  [[nodiscard]] bool Contains(Point point) const {
    return point.x >= x && point.x < Right() && point.y >= y &&
           point.y < Bottom();
  }
  [[nodiscard]] Rect Translated(Point offset) const {
    return Rect{x + offset.x, y + offset.y, width, height};
  }
  [[nodiscard]] Rect United(const Rect& other) const {
    if (Empty()) {
      return other;
    }
    if (other.Empty()) {
      return *this;
    }
    const float left = std::min(x, other.x);
    const float top = std::min(y, other.y);
    return Rect{left, top, std::max(Right(), other.Right()) - left,
                std::max(Bottom(), other.Bottom()) - top};
  }
  [[nodiscard]] Rect Inflated(float amount) const {
    return Rect{x - amount, y - amount, width + (2 * amount),
                height + (2 * amount)};
  }
  [[nodiscard]] Rect Intersected(const Rect& other) const {
    const float left = std::max(x, other.x);
    const float top = std::max(y, other.y);
    const float right = std::min(Right(), other.Right());
    const float bottom = std::min(Bottom(), other.Bottom());
    return Rect{left, top, std::max(0.0F, right - left),
                std::max(0.0F, bottom - top)};
  }
  friend bool operator==(const Rect&, const Rect&) = default;
};

struct Rgba {
  constexpr Rgba() = default;
  constexpr Rgba(float r, float g, float b, float a)
      : red(r), green(g), blue(b), alpha(a) {}
  float red = 0;
  float green = 0;
  float blue = 0;
  float alpha = 0;
  friend bool operator==(const Rgba&, const Rgba&) = default;
};

struct Affine {
  float a = 1;
  float b = 0;
  float c = 0;
  float d = 1;
  float e = 0;
  float f = 0;

  [[nodiscard]] static Affine Translation(float x, float y) {
    return Affine{.a = 1, .b = 0, .c = 0, .d = 1, .e = x, .f = y};
  }
  [[nodiscard]] Point Apply(Point point) const {
    return Point{(a * point.x) + (c * point.y) + e,
                 (b * point.x) + (d * point.y) + f};
  }
  [[nodiscard]] Rect Bounds(const Rect& rect) const {
    const Point origin = Apply(Point{rect.x, rect.y});
    const float xx = a * rect.width;
    const float xy = b * rect.width;
    const float yx = c * rect.height;
    const float yy = d * rect.height;
    return Rect{origin.x + std::min(0.0F, xx) + std::min(0.0F, yx),
                origin.y + std::min(0.0F, xy) + std::min(0.0F, yy),
                std::abs(xx) + std::abs(yx), std::abs(xy) + std::abs(yy)};
  }
  [[nodiscard]] Affine After(const Affine& first) const {
    return Affine{.a = (a * first.a) + (c * first.b),
                  .b = (b * first.a) + (d * first.b),
                  .c = (a * first.c) + (c * first.d),
                  .d = (b * first.c) + (d * first.d),
                  .e = (a * first.e) + (c * first.f) + e,
                  .f = (b * first.e) + (d * first.f) + f};
  }
  friend bool operator==(const Affine&, const Affine&) = default;
};

[[nodiscard]] inline Rgba Scaled(const Rgba& color, float alpha_factor) {
  return Rgba{color.red, color.green, color.blue, color.alpha * alpha_factor};
}

}

#endif
