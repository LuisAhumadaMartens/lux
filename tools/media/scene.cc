#include "scene.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <span>
#include <stdexcept>
#include <thread>
#include <vector>

namespace lux::media {
namespace {

constexpr double kPqM1 = 2610.0 / 16384.0;
constexpr double kPqM2 = 2523.0 / 4096.0 * 128.0;
constexpr double kPqC1 = 3424.0 / 4096.0;
constexpr double kPqC2 = 2413.0 / 4096.0 * 32.0;
constexpr double kPqC3 = 2392.0 / 4096.0 * 32.0;
constexpr double kPqPeakNits = 10000.0;
constexpr float kDiffuseWhiteNits = 203.0F;
constexpr float kReferenceHeight = 1080.0F;
constexpr float kHorizon = 720.0F;
constexpr float kSkyDepth = 610.0F;
constexpr int kSubColumns = 4;
constexpr int kPqTableSize = 1 << 16;

struct Colour {
  float r;
  float g;
  float b;
};

Colour operator+(Colour a, Colour b) {
  return {.r = a.r + b.r, .g = a.g + b.g, .b = a.b + b.b};
}

Colour operator*(Colour a, float scale) {
  return {.r = a.r * scale, .g = a.g * scale, .b = a.b * scale};
}

Colour Mix(Colour a, Colour b, float amount) {
  return a * (1.0F - amount) + b * amount;
}

float Linear(std::uint32_t channel) {
  const float value = static_cast<float>(channel) / 255.0F;
  return value <= 0.04045F ? value / 12.92F
                           : std::pow((value + 0.055F) / 1.055F, 2.4F);
}

Colour FromSrgb(std::uint32_t rgb) {
  const float r = Linear((rgb >> 16U) & 0xFFU);
  const float g = Linear((rgb >> 8U) & 0xFFU);
  const float b = Linear(rgb & 0xFFU);
  return Colour{.r = (0.627404F * r) + (0.329283F * g) + (0.043313F * b),
                .g = (0.069097F * r) + (0.919540F * g) + (0.011362F * b),
                .b = (0.016391F * r) + (0.088013F * g) + (0.895595F * b)} *
         kDiffuseWhiteNits;
}

float Hash(std::int64_t index, std::uint32_t salt) {
  std::uint64_t value =
      (static_cast<std::uint64_t>(index) * std::uint64_t{0x9E3779B97F4A7C15}) +
      (std::uint64_t{salt} * std::uint64_t{0xBF58476D1CE4E5B9});
  value ^= value >> 31U;
  value *= std::uint64_t{0x94D049BB133111EB};
  value ^= value >> 29U;
  return static_cast<float>(value >> 40U) / 16777216.0F;
}

float Noise(float x, std::uint32_t salt) {
  const float cell = std::floor(x);
  const auto index = static_cast<std::int64_t>(cell);
  return std::lerp(Hash(index, salt), Hash(index + 1, salt), x - cell);
}

struct Ridge {
  float parallax;
  float base;
  float height;
  float wavelength;
  float tree_spacing;
  float tree_height;
  std::uint32_t salt;
  std::uint32_t colour;
};

constexpr std::array<Ridge, 5> kRidges{{
    {.parallax = 0.12F,
     .base = 690.0F,
     .height = 330.0F,
     .wavelength = 310.0F,
     .tree_spacing = 0.0F,
     .tree_height = 0.0F,
     .salt = 11,
     .colour = 0x927CCD},
    {.parallax = 0.22F,
     .base = 735.0F,
     .height = 350.0F,
     .wavelength = 270.0F,
     .tree_spacing = 0.0F,
     .tree_height = 0.0F,
     .salt = 23,
     .colour = 0x5060C0},
    {.parallax = 0.36F,
     .base = 750.0F,
     .height = 210.0F,
     .wavelength = 220.0F,
     .tree_spacing = 0.0F,
     .tree_height = 0.0F,
     .salt = 37,
     .colour = 0x253E98},
    {.parallax = 0.62F,
     .base = 752.0F,
     .height = 90.0F,
     .wavelength = 420.0F,
     .tree_spacing = 27.0F,
     .tree_height = 62.0F,
     .salt = 41,
     .colour = 0x10225A},
    {.parallax = 1.0F,
     .base = 1075.0F,
     .height = 150.0F,
     .wavelength = 640.0F,
     .tree_spacing = 71.0F,
     .tree_height = 210.0F,
     .salt = 53,
     .colour = 0x071431},
}};

constexpr std::size_t kFarRidges = 4;

float Ground(const Ridge& ridge, float x) {
  const float wave = x / ridge.wavelength;
  const float shape = (0.62F * Noise(wave, ridge.salt)) +
                      (0.27F * Noise(wave * 2.7F, ridge.salt + 1)) +
                      (0.11F * Noise(wave * 7.1F, ridge.salt + 2));
  return ridge.base - (ridge.height * shape);
}

float RidgeTop(const Ridge& ridge, float x) {
  float top = Ground(ridge, x);
  if (ridge.tree_spacing <= 0.0F) {
    return top;
  }
  const auto cell =
      static_cast<std::int64_t>(std::floor(x / ridge.tree_spacing));
  for (std::int64_t tree = cell - 1; tree <= cell + 1; ++tree) {
    const float centre = (static_cast<float>(tree) + Hash(tree, ridge.salt)) *
                         ridge.tree_spacing;
    const float height =
        ridge.tree_height * (0.45F + 0.75F * Hash(tree, ridge.salt + 3));
    const float half_width = height * 0.24F;
    const float distance = std::abs(x - centre) / half_width;
    if (distance >= 1.0F) {
      continue;
    }
    const float branches = (distance * 6.0F) - std::floor(distance * 6.0F);
    const float rise = height * ((1.0F - distance) * 0.9F + branches * 0.1F);
    top = std::min(top, Ground(ridge, centre) - rise);
  }
  return top;
}

struct Column {
  std::array<float, kSubColumns> top;
  float highest;
  float lowest;

  [[nodiscard]] float Coverage(float row, float row_height) const {
    if (row >= lowest) {
      return 1.0F;
    }
    if (row + row_height <= highest) {
      return 0.0F;
    }
    float sum = 0.0F;
    for (const float edge : top) {
      sum += std::clamp((row + row_height - edge) / row_height, 0.0F, 1.0F);
    }
    return sum / static_cast<float>(kSubColumns);
  }
};

using Columns = std::vector<std::vector<Column>>;

struct Stop {
  float at;
  std::uint32_t rgb;
};

constexpr std::array<Stop, 5> kSkyStops{{
    {.at = 0.0F, .rgb = 0x081948},
    {.at = 0.39F, .rgb = 0x4B6AE4},
    {.at = 0.68F, .rgb = 0xBD99EC},
    {.at = 0.88F, .rgb = 0xFFB7A0},
    {.at = 1.0F, .rgb = 0xFFDFAE},
}};

struct Palette {
  std::vector<Colour> sky;
  std::vector<Colour> ridges;
  Colour water_far;
  Colour water_near;
  Colour sun;
  Colour glow;
  Colour shimmer;
  Colour cloud;
  Colour bird;
  Colour star;
};

Palette MakePalette() {
  Palette palette{};
  for (const Stop& stop : kSkyStops) {
    palette.sky.push_back(FromSrgb(stop.rgb));
  }
  for (const Ridge& ridge : kRidges) {
    palette.ridges.push_back(FromSrgb(ridge.colour));
  }
  palette.water_far = FromSrgb(0xDBB6EA);
  palette.water_near = FromSrgb(0x081A4D);
  palette.sun = Colour{.r = 1.0F, .g = 0.93F, .b = 0.74F} * 1000.0F;
  palette.glow = Colour{.r = 1.0F, .g = 0.42F, .b = 0.24F} * 150.0F;
  palette.shimmer = Colour{.r = 1.0F, .g = 0.76F, .b = 0.42F} * 420.0F;
  palette.cloud = FromSrgb(0xFFD2CB);
  palette.bird = FromSrgb(0x243675);
  palette.star = Colour{.r = 1.0F, .g = 1.0F, .b = 1.0F} * 420.0F;
  return palette;
}

Colour Sky(const Palette& palette, float y) {
  const float at = std::clamp(y / kSkyDepth, 0.0F, 1.0F);
  const std::span<const Stop> stops(kSkyStops);
  std::size_t upper = 1;
  while (upper + 1 < stops.size() && at > stops[upper].at) {
    ++upper;
  }
  const float from = stops[upper - 1].at;
  return Mix(palette.sky[upper - 1], palette.sky[upper],
             (at - from) / (stops[upper].at - from));
}

struct Frame {
  float seconds;
  float camera;
  float sun_x;
  float sun_y;
};

Frame MakeFrame(double seconds) {
  const auto camera = static_cast<float>(CameraPosition(seconds));
  const auto time = static_cast<float>(seconds);
  return {.seconds = time,
          .camera = camera,
          .sun_x = 1320.0F - (camera * 0.03F),
          .sun_y = 405.0F + (time * 2.0F)};
}

Colour Stars(const Palette& palette, const Frame& frame, Colour under, float x,
             float y) {
  if (y > 320.0F) {
    return under;
  }
  constexpr float kCell = 64.0F;
  const float world = x + (frame.camera * 0.02F);
  const auto column = static_cast<std::int64_t>(std::floor(world / kCell));
  const auto row = static_cast<std::int64_t>(std::floor(y / kCell));
  const std::int64_t key = (column * 1021) + row;
  if (Hash(key, 61) > 0.34F) {
    return under;
  }
  const float centre_x = (static_cast<float>(column) + Hash(key, 67)) * kCell;
  const float centre_y = (static_cast<float>(row) + Hash(key, 71)) * kCell;
  const float radius = 0.8F + (1.6F * Hash(key, 73));
  const float distance = std::hypot(world - centre_x, y - centre_y);
  const float twinkle =
      0.75F +
      (0.25F * std::sin((frame.seconds * 3.0F) + (Hash(key, 79) * 6.28F)));
  const float cover = std::clamp(radius - distance + 0.5F, 0.0F, 1.0F) *
                      (1.0F - y / 320.0F) * twinkle;
  return Mix(under, palette.star, cover);
}

Colour Sun(const Palette& palette, const Frame& frame, Colour under, float x,
           float y, float pixel) {
  const float distance = std::hypot(x - frame.sun_x, y - frame.sun_y);
  const float falloff = std::exp(-distance / 170.0F);
  const Colour lit =
      under + palette.glow * ((falloff * falloff) + (falloff * 0.3F));
  const float cover =
      std::clamp(((92.0F - distance) / pixel) + 0.5F, 0.0F, 1.0F);
  return Mix(lit, palette.sun, cover);
}

Colour Clouds(const Palette& palette, const Frame& frame, Colour under, float x,
              float y) {
  const float world = x + (frame.camera * 0.08F) + (frame.seconds * 14.0F);
  Colour colour = under;
  for (std::uint32_t band = 0; band < 3; ++band) {
    const float centre = 190.0F + (92.0F * static_cast<float>(band));
    const float body =
        Noise(world / 260.0F, 83 + band) * Noise(world / 90.0F, 89 + band);
    const float half_height = std::max(body - 0.2F, 0.0F) * 34.0F;
    if (half_height <= 0.0F) {
      continue;
    }
    const float cover =
        std::clamp(half_height - std::abs(y - centre), 0.0F, 1.0F);
    colour = Mix(colour, palette.cloud, cover * 0.3F);
  }
  return colour;
}

Colour Birds(const Palette& palette, const Frame& frame, Colour under, float x,
             float y, float pixel) {
  Colour colour = under;
  for (int bird = 0; bird < 4; ++bird) {
    const auto offset = static_cast<float>(bird);
    const float travel = (frame.seconds * (150.0F + 22.0F * offset)) +
                         (260.0F * offset) - (frame.camera * 0.4F);
    float centre_x = std::fmod(travel, 2400.0F);
    centre_x += centre_x < 0.0F ? 2160.0F : -240.0F;
    const float centre_y = 250.0F + (41.0F * offset) +
                           (12.0F * std::sin((frame.seconds * 1.7F) + offset));
    const float span = 30.0F - (4.0F * offset);
    const float dx = std::abs(x - centre_x) / span;
    if (dx >= 1.0F || std::abs(y - centre_y) > span) {
      continue;
    }
    const float flap =
        std::sin((frame.seconds * 9.0F) + (offset * 2.1F)) * 0.35F;
    const float wing =
        centre_y -
        (span * (std::sin(dx * std::numbers::pi_v<float>) * 0.28F + flap * dx));
    const float thickness = span * 0.11F * (1.0F - dx);
    const float cover = std::clamp(
        ((thickness - std::abs(y - wing)) / pixel) + 0.5F, 0.0F, 1.0F);
    colour = Mix(colour, palette.bird, cover);
  }
  return colour;
}

Colour Air(const Palette& palette, const Frame& frame, float x, float y,
           float pixel) {
  Colour colour = Sky(palette, y);
  colour = Stars(palette, frame, colour, x, y);
  colour = Sun(palette, frame, colour, x, y, pixel);
  return Clouds(palette, frame, colour, x, y);
}

Colour Water(const Palette& palette, const Frame& frame, const Columns& columns,
             std::size_t column, std::size_t width, float x, float y) {
  const float depth = y - kHorizon;
  const float nearness = depth / (kReferenceHeight - kHorizon);
  const float ripple = std::sin((depth * 0.23F) - (frame.seconds * 4.0F)) +
                       std::sin((depth * 0.071F) + (frame.seconds * 2.3F));
  Colour colour = Mix(palette.water_far, palette.water_near,
                      std::clamp(std::sqrt(nearness), 0.0F, 1.0F));
  const auto shift = static_cast<std::ptrdiff_t>(
      ripple * nearness * static_cast<float>(width) / 260.0F);
  const auto mirrored = static_cast<std::size_t>(
      std::clamp(static_cast<std::ptrdiff_t>(column) + shift, std::ptrdiff_t{0},
                 static_cast<std::ptrdiff_t>(width) - 1));
  const float reflected = kHorizon - (depth * 1.35F);
  for (std::size_t ridge = 0; ridge < kFarRidges; ++ridge) {
    if (reflected >= columns[ridge][mirrored].highest) {
      colour = Mix(colour, palette.ridges[ridge], 0.55F);
    }
  }
  const float glint =
      std::sin((depth * 0.9F) + (std::sin(depth * 0.17F) * 3.0F) -
               (frame.seconds * 6.0F));
  const float reach =
      46.0F + (100.0F * nearness) +
      (34.0F * std::sin((depth * 0.31F) + (frame.seconds * 3.1F)));
  const float across = std::abs(x - frame.sun_x + (ripple * 9.0F)) / reach;
  if (glint > 0.25F && across < 1.0F) {
    colour = Mix(colour, palette.shimmer,
                 (1.0F - across * across) * (1.0F - nearness * 0.75F) *
                     std::min((glint - 0.25F) * 3.0F, 1.0F));
  }
  return colour;
}

Columns MakeColumns(const Frame& frame, std::size_t width, float left,
                    float pixel) {
  Columns columns;
  for (const Ridge& ridge : kRidges) {
    std::vector<Column>& layer = columns.emplace_back(width);
    for (std::size_t c = 0; c < width; ++c) {
      Column& column = layer[c];
      float offset = 0.5F / static_cast<float>(kSubColumns);
      for (float& top : column.top) {
        const float x = left + ((static_cast<float>(c) + offset) * pixel);
        top = RidgeTop(ridge, x + (frame.camera * ridge.parallax));
        offset += 1.0F / static_cast<float>(kSubColumns);
      }
      const auto [highest, lowest] = std::ranges::minmax(column.top);
      column.highest = highest;
      column.lowest = lowest;
    }
  }
  return columns;
}

struct View {
  Palette palette;
  Frame frame;
  Columns columns;
  std::size_t width;
  float left;
  float pixel;
};

Colour Shade(const View& view, std::size_t column, float top) {
  const float x =
      view.left + ((static_cast<float>(column) + 0.5F) * view.pixel);
  const float y = top + (view.pixel / 2.0F);
  Colour colour = y < kHorizon ? Air(view.palette, view.frame, x, y, view.pixel)
                               : Water(view.palette, view.frame, view.columns,
                                       column, view.width, x, y);
  const std::size_t first = y < kHorizon ? 0 : kFarRidges;
  for (std::size_t r = first; r < view.columns.size(); ++r) {
    const float cover = view.columns[r][column].Coverage(top, view.pixel);
    if (cover > 0.0F) {
      colour = Mix(colour, view.palette.ridges[r], cover);
    }
  }
  return Birds(view.palette, view.frame, colour, x, y, view.pixel);
}

void Quantise(std::span<const float> table, Colour colour, float dither,
              std::span<std::uint16_t> out) {
  const std::array<float, 3> channels{colour.r, colour.g, colour.b};
  std::size_t k = 0;
  for (const float channel : channels) {
    const float share =
        std::clamp(channel / static_cast<float>(kPqPeakNits), 0.0F, 1.0F);
    const float position =
        std::sqrt(std::sqrt(share)) * static_cast<float>(kPqTableSize);
    const auto index = std::min(static_cast<std::size_t>(position),
                                std::size_t{kPqTableSize - 1});
    const float signal = std::lerp(table[index], table[index + 1],
                                   position - static_cast<float>(index));
    const auto code = static_cast<std::uint32_t>(
        std::clamp((signal * 1023.0F) + dither + 0.5F, 0.0F, 1023.0F));
    out[k++] = static_cast<std::uint16_t>((code << 6U) | (code >> 4U));
  }
}

}

double PqEncode(double nits) {
  const double power =
      std::pow(std::clamp(nits / kPqPeakNits, 0.0, 1.0), kPqM1);
  return std::pow((kPqC1 + kPqC2 * power) / (1.0 + kPqC3 * power), kPqM2);
}

double PqDecode(double signal) {
  const double power = std::pow(std::clamp(signal, 0.0, 1.0), 1.0 / kPqM2);
  return kPqPeakNits *
         std::pow(std::max(power - kPqC1, 0.0) / (kPqC2 - kPqC3 * power),
                  1.0 / kPqM1);
}

double CameraPosition(double seconds) {
  struct Key {
    double seconds;
    double position;
  };
  constexpr std::array<Key, 6> kCameraKeys{
      {{.seconds = 0.0, .position = 0.0},
       {.seconds = 8.0, .position = 480.0},
       {.seconds = 11.0, .position = 3360.0},
       {.seconds = 18.0, .position = 3780.0},
       {.seconds = 21.0, .position = 9540.0},
       {.seconds = 30.0, .position = 10080.0}}};
  const std::span<const Key> keys(kCameraKeys);
  std::size_t upper = 1;
  while (upper + 1 < keys.size() && seconds > keys[upper].seconds) {
    ++upper;
  }
  const Key& from = keys[upper - 1];
  const Key& to = keys[upper];
  return from.position +
         ((seconds - from.seconds) * (to.position - from.position) /
          (to.seconds - from.seconds));
}

Scene::Scene(int width, int height, int frames_per_second)
    : width_(width), height_(height), frames_per_second_(frames_per_second) {
  if (width < 16 || width > 7680 || height < 16 || height > 4320 ||
      frames_per_second < 1 || frames_per_second > 240) {
    throw std::invalid_argument("unsupported scene size or frame rate");
  }
  pq_table_.resize(kPqTableSize + 1);
  for (int i = 0; i <= kPqTableSize; ++i) {
    const double root = static_cast<double>(i) / kPqTableSize;
    const double square = root * root;
    pq_table_[static_cast<std::size_t>(i)] =
        static_cast<float>(PqEncode(square * square * kPqPeakNits));
  }
}

std::size_t Scene::SamplesPerFrame() const {
  return static_cast<std::size_t>(width_) * static_cast<std::size_t>(height_) *
         std::size_t{3};
}

void Scene::Render(std::int64_t frame_index, unsigned threads,
                   std::span<std::uint16_t> rgb) const {
  if (rgb.size() != SamplesPerFrame()) {
    throw std::invalid_argument("frame buffer has the wrong size");
  }
  const float pixel = kReferenceHeight / static_cast<float>(height_);
  const auto width = static_cast<std::size_t>(width_);
  const float left = (1920.0F - (static_cast<float>(width_) * pixel)) / 2.0F;
  const Frame frame = MakeFrame(static_cast<double>(frame_index) /
                                static_cast<double>(frames_per_second_));
  const View view{.palette = MakePalette(),
                  .frame = frame,
                  .columns = MakeColumns(frame, width, left, pixel),
                  .width = width,
                  .left = left,
                  .pixel = pixel};

  const auto render_rows = [&](int first, int step) {
    for (int row = first; row < height_; row += step) {
      const float top = static_cast<float>(row) * pixel;
      for (std::size_t c = 0; c < width; ++c) {
        const std::size_t at = (static_cast<std::size_t>(row) * width) + c;
        const float dither =
            Hash((static_cast<std::int64_t>(at) * 4099) + frame_index, 97) -
            0.5F;
        Quantise(pq_table_, Shade(view, c, top), dither,
                 rgb.subspan(at * std::size_t{3}, 3));
      }
    }
  };

  const int workers = static_cast<int>(std::clamp(threads, 1U, 64U));
  std::vector<std::jthread> pool;
  pool.reserve(static_cast<std::size_t>(workers - 1));
  for (int worker = 1; worker < workers; ++worker) {
    pool.emplace_back(render_rows, worker, workers);
  }
  render_rows(0, workers);
}

}
