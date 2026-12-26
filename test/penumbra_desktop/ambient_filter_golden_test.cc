#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <map>
#include <memory>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/statusor.h"
#include "offscreen_presenter.h"
#include "overlay_quads.h"
#include "penumbra/desktop/video/ambient_fill.h"
#include "penumbra/desktop/video/ambient_filter.h"
#include "penumbra/desktop/video/presenter.h"
#include "penumbra/desktop/video/video_geometry.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/stream_info.h"
#include "test_frames.h"
#include "umbra/base/json.h"

namespace penumbra::desktop {
namespace {

using testing::AvailableBackends;
using testing::CreateOffscreenPresenter;
using testing::OffscreenOptions;
using testing::OffscreenPresenter;
using testing::PresenterBackend;
using testing::TestFrame;
using umbra::base::JsonValue;

constexpr VideoColour kRaw{.red = 0, .green = 0, .blue = 0, .alpha = 0};
constexpr VideoColour kFill{.red = 40, .green = 80, .blue = 120, .alpha = 255};
constexpr int32_t kBoxWidth = 320;
constexpr int32_t kBoxHeight = 180;
constexpr int32_t kFrameHeight = 120;
constexpr int32_t kColumn = 70;
constexpr int32_t kLetterboxRow = 10;
constexpr int kTolerance = 6;

double Number(const JsonValue& value) {
  const auto* number = std::get_if<umbra::base::JsonNumber>(&value.value);
  EXPECT_NE(number, nullptr);
  return number == nullptr ? 0.0 : number->AsDouble().value_or(0.0);
}

const JsonValue& Field(const JsonValue& value, std::string_view key) {
  static const JsonValue kMissing;
  const JsonValue* found = value.Find(key);
  EXPECT_NE(found, nullptr) << key;
  return found == nullptr ? kMissing : *found;
}

const JsonValue::Array& Items(const JsonValue& value) {
  static const JsonValue::Array kMissing;
  const auto* array = std::get_if<JsonValue::Array>(&value.value);
  EXPECT_NE(array, nullptr);
  return array == nullptr ? kMissing : *array;
}

VideoFilterKind Kind(const JsonValue& value) {
  using enum VideoFilterKind;
  static const std::map<std::string, VideoFilterKind> kKinds = {
      {"brightness", kBrightness},
      {"contrast", kContrast},
      {"saturate", kSaturate},
      {"tint", kTint},
      {"opacity", kOpacity},
      {"vignette", kVignette},
      {"noise", kNoise}};
  return kKinds.at(std::get<std::string>(value.value));
}

uint8_t Byte(const JsonValue& value) {
  return static_cast<uint8_t>(Number(value));
}

VideoFilterStack Stack(const JsonValue& value) {
  VideoFilterStack stack;
  for (const JsonValue& item : Items(value)) {
    if (std::get<std::string>(Field(item, "op").value) == "blur") {
      stack.blur_percent =
          static_cast<float>(Number(Field(item, "radius_percent")));
      continue;
    }
    VideoFilterOperation& operation =
        stack.operations.at(stack.operation_count++);
    operation.kind = Kind(Field(item, "op"));
    operation.amount = static_cast<float>(Number(Field(item, "amount")));
    if (const JsonValue* colour = item.Find("color")) {
      const JsonValue::Array& parts = Items(*colour);
      operation.colour = {.red = Byte(parts.at(0)),
                          .green = Byte(parts.at(1)),
                          .blue = Byte(parts.at(2)),
                          .alpha = Byte(parts.at(3))};
    }
  }
  return stack;
}

size_t Offset(PixelSize size, int32_t x, int32_t y) {
  return ((static_cast<size_t>(y) * static_cast<size_t>(size.width)) +
          static_cast<size_t>(x)) *
         4;
}

RgbaImage Uniform(PixelSize size, const std::vector<uint8_t>& pixel) {
  RgbaImage image;
  image.size = size;
  const size_t count =
      static_cast<size_t>(size.width) * static_cast<size_t>(size.height);
  for (size_t index = 0; index < count; ++index) {
    image.pixels.insert(image.pixels.end(), pixel.begin(), pixel.end());
  }
  return image;
}

ColorSpace Bt709() {
  ColorSpace color;
  color.primaries = 1;
  color.transfer = 1;
  color.matrix = 1;
  return color;
}

JsonValue ReadJson(const char* path) {
  const std::ifstream file(path);
  std::stringstream text;
  text << file.rdbuf();
  auto parsed = umbra::base::ParseJson(text.str(), umbra::base::JsonLimits{});
  EXPECT_TRUE(parsed.ok()) << parsed.status();
  return parsed.ok() ? *std::move(parsed) : JsonValue{};
}

TestFrame SplitFrame(PixelSize size, const JsonValue::Array& left,
                     const JsonValue::Array& right) {
  TestFrame frame(PixelFormat::kI420, size.width, size.height, Bt709());
  for (int32_t y = 0; y < size.height; ++y) {
    for (int32_t x = 0; x < size.width; ++x) {
      frame.SetLuma(x, y, Byte((x < size.width / 2 ? left : right).at(0)));
    }
  }
  const int32_t chroma_width = frame.Layout().chroma_width;
  for (int32_t y = 0; y < frame.Layout().chroma_height; ++y) {
    for (int32_t x = 0; x < chroma_width; ++x) {
      const JsonValue::Array& side = x < chroma_width / 2 ? left : right;
      frame.SetChroma(x, y, Byte(side.at(1)), Byte(side.at(2)));
    }
  }
  frame.Frame().presentation_time = MediaTime::FromMilliseconds(0);
  return frame;
}

TestFrame WhiteFrame() {
  TestFrame frame(PixelFormat::kI420, kBoxWidth, kFrameHeight, Bt709());
  for (int32_t y = 0; y < kFrameHeight; ++y) {
    for (int32_t x = 0; x < kBoxWidth; ++x) {
      frame.SetLuma(x, y, 235);
    }
  }
  for (int32_t y = 0; y < frame.Layout().chroma_height; ++y) {
    for (int32_t x = 0; x < frame.Layout().chroma_width; ++x) {
      frame.SetChroma(x, y, 128, 128);
    }
  }
  frame.Frame().presentation_time = MediaTime::FromMilliseconds(0);
  return frame;
}

class AmbientFilterGoldenTest
    : public ::testing::TestWithParam<PresenterBackend> {
 protected:
  void SetUp() override {
    OffscreenOptions options;
    options.logical_size = testing::Size(kBoxWidth, kBoxHeight);
    options.ambient.conditions = [] { return AmbientConditions{}; };
    options.ambient.clock_ns = [this] { return now_ns_; };
    presenter_ = CreateOffscreenPresenter(GetParam(), options);
    if (presenter_ == nullptr) {
      GTEST_SKIP() << "The presenter is unavailable";
    }
  }

  RgbaImage Filter(const RgbaImage& input,
                   const std::vector<AmbientFilterPass>& passes) {
    absl::StatusOr<RgbaImage> output = presenter_->FilterImage(input, passes);
    EXPECT_TRUE(output.ok()) << output.status();
    return output.ok() ? *output : Uniform(input.size, {0, 0, 0, 0});
  }

  void Present(const TestFrame* frame, const VideoFilterStack& stack) {
    PresentRequest request;
    request.frame = frame == nullptr ? nullptr : &frame->Frame();
    request.fill = {
        .mode = VideoFillMode::kAmbient, .colour = kFill, .filter = stack};
    request.source = 1;
    ASSERT_TRUE(presenter_->Get().Present(request).ok());
  }

  void Settle(const VideoFilterStack& stack) {
    now_ns_ += 2 * kAmbientFadeInNs;
    Present(nullptr, stack);
    now_ns_ += 2 * kAmbientFadeInNs;
    Present(nullptr, stack);
  }

  void ExpectLetterbox(int red, int green, int blue, const char* what) {
    const absl::StatusOr<RgbaImage> image = presenter_->ReadbackTarget();
    ASSERT_TRUE(image.ok()) << image.status();
    const size_t offset = Offset(image->size, kColumn, kLetterboxRow);
    EXPECT_LE(std::abs(image->pixels.at(offset) - red), kTolerance) << what;
    EXPECT_LE(std::abs(image->pixels.at(offset + 1) - green), kTolerance)
        << what;
    EXPECT_LE(std::abs(image->pixels.at(offset + 2) - blue), kTolerance)
        << what;
  }

  int64_t now_ns_ = 1'000'000'000;
  std::unique_ptr<OffscreenPresenter> presenter_;
};

TEST_P(AmbientFilterGoldenTest, TheColourPassMatchesEverySharedVector) {
  const JsonValue vectors = ReadJson(LUX_FILTER_VECTORS);
  const double tolerance = Number(Field(vectors, "tolerance"));
  ASSERT_FALSE(Items(Field(vectors, "cases")).empty());
  for (const JsonValue& item : Items(Field(vectors, "cases"))) {
    SCOPED_TRACE(std::get<std::string>(Field(item, "name").value));
    const JsonValue::Array& input = Items(Field(item, "input"));
    const JsonValue::Array& position = Items(Field(item, "position"));
    const JsonValue::Array& extent = Items(Field(item, "size"));
    const JsonValue::Array& expected = Items(Field(item, "expected"));
    const PixelSize size{.width = static_cast<int32_t>(Number(extent.at(0))),
                         .height = static_cast<int32_t>(Number(extent.at(1)))};
    const RgbaImage output =
        Filter(Uniform(size, {Byte(input.at(0)), Byte(input.at(1)),
                              Byte(input.at(2)), Byte(input.at(3))}),
               {AmbientColourPass(Stack(Field(item, "stack")), kRaw, size)});
    const size_t offset =
        Offset(size, static_cast<int32_t>(Number(position.at(0))),
               static_cast<int32_t>(Number(position.at(1))));
    for (size_t channel = 0; channel < 4; ++channel) {
      EXPECT_NEAR(output.pixels.at(offset + channel),
                  Number(expected.at(channel)), tolerance)
          << "channel " << channel;
    }
  }
}

TEST_P(AmbientFilterGoldenTest, ATranslucentResultLiesOverTheFillColour) {
  VideoFilterStack stack;
  stack.operation_count = 1;
  stack.operations.at(0) = {.kind = VideoFilterKind::kOpacity, .amount = 0.5F};
  const PixelSize size = testing::Size(4, 4);
  const RgbaImage output = Filter(Uniform(size, {240, 240, 240, 255}),
                                  {AmbientColourPass(stack, kFill, size)});
  EXPECT_NEAR(output.pixels.at(0), 140, 1);
  EXPECT_NEAR(output.pixels.at(1), 160, 1);
  EXPECT_NEAR(output.pixels.at(2), 180, 1);
  EXPECT_EQ(output.pixels.at(3), 255);
}

TEST_P(AmbientFilterGoldenTest, ABlurSpreadsAnEdgeAndKeepsFlatAreas) {
  const PixelSize size = testing::Size(128, 64);
  RgbaImage input = Uniform(size, {0, 0, 0, 255});
  for (int32_t y = 0; y < size.height; ++y) {
    for (int32_t x = size.width / 2; x < size.width; ++x) {
      for (size_t channel = 0; channel < 3; ++channel) {
        input.pixels.at(Offset(size, x, y) + channel) = 200;
      }
    }
  }
  VideoFilterStack stack;
  stack.blur_percent = 5.0F;
  const RgbaImage output =
      Filter(input, PlanAmbientFilter(stack, kRaw, size, size));
  ASSERT_EQ(output.size, size);
  const auto at = [&](int32_t x, int32_t y) {
    return static_cast<int>(output.pixels.at(Offset(size, x, y)));
  };
  EXPECT_NEAR(at(4, 32), 0, 1);
  EXPECT_NEAR(at(123, 32), 200, 1);
  EXPECT_NEAR(at(63, 32) + at(64, 32), 200, 12);
  EXPECT_GT(at(61, 32), 20);
  EXPECT_LT(at(66, 32), 180);
  for (int32_t x = 1; x < size.width; ++x) {
    EXPECT_GE(at(x, 32), at(x - 1, 32) - 1) << x;
  }
  EXPECT_NEAR(at(61, 2), at(61, 61), 1);
}

TEST_P(AmbientFilterGoldenTest, TheFillIsDrawnThroughTheStack) {
  const TestFrame frame = WhiteFrame();
  VideoFilterStack dim;
  dim.blur_percent = 8.0F;
  dim.operation_count = 1;
  dim.operations.at(0) = {.kind = VideoFilterKind::kBrightness, .amount = 0.5F};
  Present(&frame, dim);
  Settle(dim);
  ExpectLetterbox(128, 128, 128, "dimmed");

  VideoFilterStack tinted = dim;
  tinted.operations.at(0) = {
      .kind = VideoFilterKind::kTint,
      .amount = 1.0F,
      .colour = {.red = 200, .green = 0, .blue = 0, .alpha = 255}};
  Settle(tinted);
  ExpectLetterbox(200, 0, 0, "a new stack refilters the paused picture");

  Settle(VideoFilterStack{});
  ExpectLetterbox(255, 255, 255, "no stack draws the unfiltered copy");
}

class AmbientFilterParityTest
    : public ::testing::TestWithParam<PresenterBackend> {};

TEST_P(AmbientFilterParityTest, TheLetterboxMatchesTheWebPlayer) {
  const JsonValue parity = ReadJson(LUX_FILTER_PARITY);
  const auto size_of = [&parity](std::string_view key) {
    const JsonValue::Array& parts = Items(Field(parity, key));
    return testing::Size(static_cast<int32_t>(Number(parts.at(0))),
                         static_cast<int32_t>(Number(parts.at(1))));
  };
  const PixelSize box = size_of("box");
  const PixelSize picture = size_of("picture");
  const JsonValue::Array& fill = Items(Field(parity, "fill"));
  const JsonValue::Array& solid = Items(Field(Field(parity, "solid"), "yuv"));
  const JsonValue::Array& halves = Items(Field(Field(parity, "halves"), "yuv"));
  ASSERT_FALSE(Items(Field(parity, "cases")).empty());
  int64_t now_ns = 1'000'000'000;
  OffscreenOptions options;
  options.logical_size = testing::Size(box.width, box.height);
  options.ambient.conditions = [] { return AmbientConditions{}; };
  options.ambient.clock_ns = [&now_ns] { return now_ns; };
  for (const JsonValue& item : Items(Field(parity, "cases"))) {
    SCOPED_TRACE(std::get<std::string>(Field(item, "name").value));
    const bool split =
        std::get<std::string>(Field(item, "source").value) == "halves";
    const TestFrame frame =
        split ? SplitFrame(picture, Items(halves.at(0)), Items(halves.at(1)))
              : SplitFrame(picture, solid, solid);
    const std::unique_ptr<OffscreenPresenter> presenter =
        CreateOffscreenPresenter(GetParam(), options);
    if (presenter == nullptr) {
      GTEST_SKIP() << "The presenter is unavailable";
    }
    PresentRequest request;
    request.frame = &frame.Frame();
    request.fill = {.mode = VideoFillMode::kAmbient,
                    .colour = {.red = Byte(fill.at(0)),
                               .green = Byte(fill.at(1)),
                               .blue = Byte(fill.at(2)),
                               .alpha = 255},
                    .filter = Stack(Field(item, "stack"))};
    request.source = 1;
    ASSERT_TRUE(presenter->Get().Present(request).ok());
    request.frame = nullptr;
    for (int settle = 0; settle < 2; ++settle) {
      now_ns += 2 * kAmbientFadeInNs;
      ASSERT_TRUE(presenter->Get().Present(request).ok());
    }
    const absl::StatusOr<RgbaImage> image = presenter->ReadbackTarget();
    ASSERT_TRUE(image.ok()) << image.status();
    ASSERT_EQ(image->size, box);
    const double tolerance = Number(Field(item, "tolerance"));
    for (const JsonValue& point : Items(Field(item, "points"))) {
      const JsonValue::Array& values = Items(point);
      const auto x = static_cast<int32_t>(Number(values.at(0)));
      const auto y = static_cast<int32_t>(Number(values.at(1)));
      const size_t offset = Offset(box, x, y);
      for (size_t channel = 0; channel < 3; ++channel) {
        EXPECT_NEAR(image->pixels.at(offset + channel),
                    Number(values.at(channel + 2)), tolerance)
            << "at " << x << ',' << y << " channel " << channel;
      }
    }
  }
}

TEST_P(AmbientFilterParityTest, GlassOverThePictureMatchesTheWebPlayer) {
  const JsonValue parity = ReadJson(LUX_FILTER_PARITY);
  const JsonValue::Array& parts = Items(Field(parity, "box"));
  const PixelSize box =
      testing::Size(static_cast<int32_t>(Number(parts.at(0))),
                    static_cast<int32_t>(Number(parts.at(1))));
  const JsonValue::Array& solid = Items(Field(Field(parity, "solid"), "yuv"));
  const JsonValue::Array& plain = Items(Field(Field(parity, "solid"), "rgb"));
  const JsonValue::Array& halves = Items(Field(Field(parity, "halves"), "yuv"));
  OffscreenOptions options;
  options.logical_size = testing::Size(box.width, box.height);
  options.ambient.conditions = [] { return AmbientConditions{}; };
  for (const JsonValue& item : Items(Field(parity, "cases"))) {
    SCOPED_TRACE(std::get<std::string>(Field(item, "name").value));
    const bool split =
        std::get<std::string>(Field(item, "source").value) == "halves";
    const TestFrame frame =
        split ? SplitFrame(box, Items(halves.at(0)), Items(halves.at(1)))
              : SplitFrame(box, solid, solid);
    const std::unique_ptr<OffscreenPresenter> presenter =
        CreateOffscreenPresenter(GetParam(), options);
    if (presenter == nullptr) {
      GTEST_SKIP() << "The presenter is unavailable";
    }
    const VideoFilterStack stack = Stack(Field(item, "stack"));
    const auto source = std::make_shared<testing::GlassOverlay>();
    source->surfaces = {testing::GlassSurface{
        .box = {.x = 0, .y = 0, .width = box.width, .height = box.height},
        .filter = stack,
        .tint = {0.0F, 0.0F, 0.0F, 0.0F},
        .fallback = {0.0F, 0.0F, 0.0F, 1.0F},
        .opacity = 1.0F,
        .turned_degrees = 0.0F}};
    presenter->Get().SetOverlaySource(source);
    PresentRequest request;
    request.frame = &frame.Frame();
    request.source = 1;
    ASSERT_TRUE(presenter->Get().Present(request).ok());
    const absl::StatusOr<RgbaImage> image = presenter->ReadbackTarget();
    ASSERT_TRUE(image.ok()) << image.status();
    ASSERT_EQ(image->size, box);
    bool reveals = false;
    for (std::size_t index = 0; index < stack.operation_count; ++index) {
      reveals = reveals ||
                stack.operations.at(index).kind == VideoFilterKind::kOpacity;
    }
    const double tolerance = Number(Field(item, "tolerance"));
    for (const JsonValue& point : Items(Field(item, "points"))) {
      const JsonValue::Array& values = Items(point);
      const auto x = static_cast<int32_t>(Number(values.at(0)));
      const auto y = static_cast<int32_t>(Number(values.at(1)));
      const size_t offset = Offset(box, x, y);
      for (size_t channel = 0; channel < 3; ++channel) {
        const JsonValue& wanted =
            reveals ? plain.at(channel) : values.at(channel + 2);
        EXPECT_NEAR(image->pixels.at(offset + channel), Number(wanted),
                    tolerance)
            << "at " << x << ',' << y << " channel " << channel;
      }
    }
  }
}

INSTANTIATE_TEST_SUITE_P(Backends, AmbientFilterParityTest,
                         ::testing::ValuesIn(AvailableBackends()),
                         ::testing::PrintToStringParamName());

INSTANTIATE_TEST_SUITE_P(Backends, AmbientFilterGoldenTest,
                         ::testing::ValuesIn(AvailableBackends()),
                         ::testing::PrintToStringParamName());

}
}
