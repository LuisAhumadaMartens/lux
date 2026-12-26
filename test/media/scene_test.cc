#include "scene.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <vector>

namespace lux::media {
namespace {

constexpr int kWidth = 192;
constexpr int kHeight = 108;
constexpr int kFps = 120;

std::vector<std::uint16_t> Draw(const Scene& scene, std::int64_t frame,
                                unsigned threads = 2) {
  std::vector<std::uint16_t> pixels(scene.SamplesPerFrame());
  scene.Render(frame, threads, pixels);
  return pixels;
}

double Nits(const std::vector<std::uint16_t>& pixels, int x, int y,
            int channel = 1) {
  const std::size_t at =
      ((static_cast<std::size_t>(y) * kWidth + static_cast<std::size_t>(x)) *
       3) +
      static_cast<std::size_t>(channel);
  return PqDecode(static_cast<double>(pixels[at] >> 6) / 1023.0);
}

TEST(SceneTest, PqMatchesTheReferencePoints) {
  EXPECT_NEAR(PqEncode(203.0), 0.5807, 0.0005);
  EXPECT_NEAR(PqEncode(1000.0), 0.7518, 0.0005);
  EXPECT_NEAR(PqEncode(10000.0), 1.0, 1e-9);
  EXPECT_NEAR(PqDecode(PqEncode(48.0)), 48.0, 1e-6);
}

TEST(SceneTest, CameraPansAtTheStatedSpeeds) {
  EXPECT_DOUBLE_EQ(CameraPosition(0.0), 0.0);
  EXPECT_DOUBLE_EQ(CameraPosition(9.0) - CameraPosition(8.0), 960.0);
  EXPECT_DOUBLE_EQ(CameraPosition(20.0) - CameraPosition(19.0), 1920.0);
  EXPECT_DOUBLE_EQ(CameraPosition(17.0) - CameraPosition(16.0), 60.0);
  EXPECT_DOUBLE_EQ(CameraPosition(32.0) - CameraPosition(31.0), 60.0);
}

TEST(SceneTest, IsTheSameForAnyNumberOfThreads) {
  const Scene scene(kWidth, kHeight, kFps);
  EXPECT_EQ(Draw(scene, 1200, 1), Draw(scene, 1200, 7));
}

TEST(SceneTest, MovesBetweenFramesOfAFastPan) {
  const Scene scene(kWidth, kHeight, kFps);
  const auto first = Draw(scene, std::int64_t{9} * kFps);
  const auto second = Draw(scene, (std::int64_t{9} * kFps) + 1);
  std::size_t changed = 0;
  for (std::size_t i = 0; i < first.size(); ++i) {
    if (std::max(first[i], second[i]) - std::min(first[i], second[i]) > 1024) {
      ++changed;
    }
  }
  EXPECT_GT(changed, first.size() / 100);
}

TEST(SceneTest, HasHighlightsAboveDiffuseWhiteAndDarkSilhouettes) {
  const Scene scene(kWidth, kHeight, kFps);
  const auto pixels = Draw(scene, 0);
  double brightest = 0.0;
  for (int y = 0; y < kHeight; ++y) {
    for (int x = 0; x < kWidth; ++x) {
      brightest = std::max(brightest, Nits(pixels, x, y, 0));
    }
  }
  EXPECT_GT(brightest, 900.0);
  EXPECT_LT(brightest, 1200.0);
  EXPECT_LT(Nits(pixels, 0, kHeight - 1), 3.0);
  EXPECT_LT(Nits(pixels, kWidth / 2, 2), Nits(pixels, kWidth / 2, 30));
}

TEST(SceneTest, RejectsSizesItCannotDraw) {
  EXPECT_THROW(Scene(0, kHeight, kFps), std::invalid_argument);
  EXPECT_THROW(Scene(kWidth, kHeight, 0), std::invalid_argument);
  const Scene scene(kWidth, kHeight, kFps);
  std::vector<std::uint16_t> small(3);
  EXPECT_THROW(scene.Render(0, 1, small), std::invalid_argument);
}

}
}
