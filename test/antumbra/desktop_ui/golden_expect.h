#ifndef TEST_ANTUMBRA_DESKTOP_UI_GOLDEN_EXPECT_H_
#define TEST_ANTUMBRA_DESKTOP_UI_GOLDEN_EXPECT_H_

#include <SDL3/SDL_stdinc.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <optional>
#include <string>

#include "golden_image.h"
#include "penumbra/desktop/video/presenter.h"

namespace lux::desktop_ui::testing {

inline constexpr int kPerPixelThreshold = 24;
inline constexpr double kExceedingFractionLimit = 0.004;
inline constexpr double kMeanLimit = 0.5;

struct GoldenComparison {
  bool loaded = false;
  bool within = false;
  Comparison result;
  std::string actual_path;
  std::string diff_path;
};

inline std::string ActualPath(const std::string& name) {
  return std::string(LUX_UI_ACTUAL_DIR) + "/" + name + ".png";
}

inline std::string DiffPath(const std::string& name) {
  return std::string(LUX_UI_ACTUAL_DIR) + "/diff-" + name + ".png";
}

inline penumbra::desktop::RgbaImage DiffImage(
    const penumbra::desktop::RgbaImage& actual,
    const penumbra::desktop::RgbaImage& expected) {
  penumbra::desktop::RgbaImage diff = actual;
  for (std::size_t pixel = 0; pixel < actual.pixels.size() / 4; ++pixel) {
    const bool changed =
        actual.pixels.at(pixel * 4) != expected.pixels.at(pixel * 4) ||
        actual.pixels.at((pixel * 4) + 1) !=
            expected.pixels.at((pixel * 4) + 1) ||
        actual.pixels.at((pixel * 4) + 2) !=
            expected.pixels.at((pixel * 4) + 2);
    diff.pixels.at(pixel * 4) = changed ? 255 : 0;
    diff.pixels.at((pixel * 4) + 1) = 0;
    diff.pixels.at((pixel * 4) + 2) = 0;
    diff.pixels.at((pixel * 4) + 3) = 255;
  }
  return diff;
}

inline GoldenComparison CompareGolden(
    const std::string& golden_name, const penumbra::desktop::RgbaImage& actual,
    const std::string& artefact_name) {
  GoldenComparison outcome;
  outcome.actual_path = ActualPath(artefact_name);
  outcome.diff_path = DiffPath(artefact_name);
  const std::optional<std::string> bytes =
      ReadFile(std::string(LUX_UI_GOLDEN_DIR) + "/" + golden_name + ".png");
  if (!bytes.has_value()) {
    return outcome;
  }
  const std::optional<penumbra::desktop::RgbaImage> expected = FromPng(*bytes);
  if (!expected.has_value() || actual.size != expected->size) {
    return outcome;
  }
  outcome.loaded = true;
  outcome.result = Compare(actual, *expected, kPerPixelThreshold);
  outcome.within =
      outcome.result.exceeding_fraction <= kExceedingFractionLimit &&
      outcome.result.mean_difference <= kMeanLimit;
  if (!outcome.within) {
    WriteFile(outcome.actual_path, ToPng(actual));
    WriteFile(outcome.diff_path, ToPng(DiffImage(actual, *expected)));
  }
  return outcome;
}

inline void ExpectGolden(const std::string& name,
                         const penumbra::desktop::RgbaImage& actual) {
  const std::string golden_path =
      std::string(LUX_UI_GOLDEN_DIR) + "/" + name + ".png";
  const char* update = SDL_getenv("LUX_UI_GOLDEN_UPDATE");
  if (update != nullptr && std::string(update) == "1") {
    ASSERT_TRUE(WriteFile(golden_path, ToPng(actual)));
    return;
  }
  if (!ReadFile(golden_path).has_value()) {
    WriteFile(ActualPath(name), ToPng(actual));
    FAIL() << "Missing golden " << golden_path << "; review "
           << ActualPath(name) << " and commit it with LUX_UI_GOLDEN_UPDATE=1";
  }
  const GoldenComparison outcome = CompareGolden(name, actual, name);
  ASSERT_TRUE(outcome.loaded)
      << "Unreadable or differently sized " << golden_path;
  EXPECT_TRUE(outcome.within)
      << name << ": max " << outcome.result.max_difference << ", mean "
      << outcome.result.mean_difference << ", exceeding "
      << outcome.result.exceeding_fraction << "; actual image in "
      << outcome.actual_path;
}

}

#endif
