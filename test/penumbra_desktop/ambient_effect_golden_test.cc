#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "offscreen_presenter.h"
#include "penumbra/desktop/video/ambient_fill.h"
#include "penumbra/desktop/video/ambient_filter.h"
#include "penumbra/desktop/video/presenter.h"
#include "penumbra/desktop/video/video_geometry.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/stream_info.h"
#include "sample_effect.h"
#include "test_frames.h"

namespace penumbra::desktop {
namespace {

using testing::CreateOffscreenPresenter;
using testing::kSampleEffectName;
using testing::MakeSampleEffect;
using testing::OffscreenOptions;
using testing::OffscreenPresenter;
using testing::PresenterBackend;
using testing::TestFrame;

constexpr VideoColour kRaw{.red = 0, .green = 0, .blue = 0, .alpha = 0};
constexpr VideoColour kFill{.red = 40, .green = 80, .blue = 120, .alpha = 255};
constexpr int32_t kBoxWidth = 320;
constexpr int32_t kBoxHeight = 180;
constexpr int32_t kFrameHeight = 120;
constexpr int32_t kColumn = 70;
constexpr int32_t kLetterboxRow = 10;
constexpr int kTolerance = 6;

struct Rgb8 {
  int red = 0;
  int green = 0;
  int blue = 0;
};

constexpr Rgb8 kOrange{.red = 200, .green = 120, .blue = 40};
constexpr Rgb8 kSwapped{.red = 40, .green = 117, .blue = 199};
constexpr Rgb8 kDimmed{.red = 100, .green = 59, .blue = 20};

size_t Offset(PixelSize size, int32_t x, int32_t y) {
  return ((static_cast<size_t>(y) * static_cast<size_t>(size.width)) +
          static_cast<size_t>(x)) *
         4;
}

RgbaImage Uniform(PixelSize size, const Rgb8& colour) {
  RgbaImage image;
  image.size = size;
  const size_t count =
      static_cast<size_t>(size.width) * static_cast<size_t>(size.height);
  for (size_t index = 0; index < count; ++index) {
    image.pixels.push_back(static_cast<uint8_t>(colour.red));
    image.pixels.push_back(static_cast<uint8_t>(colour.green));
    image.pixels.push_back(static_cast<uint8_t>(colour.blue));
    image.pixels.push_back(255);
  }
  return image;
}

TestFrame OrangeFrame() {
  ColorSpace color;
  color.primaries = 1;
  color.transfer = 1;
  color.matrix = 1;
  TestFrame frame(PixelFormat::kI420, kBoxWidth, kFrameHeight, color);
  for (int32_t y = 0; y < kFrameHeight; ++y) {
    for (int32_t x = 0; x < kBoxWidth; ++x) {
      frame.SetLuma(x, y, 127);
    }
  }
  for (int32_t y = 0; y < frame.Layout().chroma_height; ++y) {
    for (int32_t x = 0; x < frame.Layout().chroma_width; ++x) {
      frame.SetChroma(x, y, 86, 167);
    }
  }
  frame.Frame().presentation_time = MediaTime::FromMilliseconds(0);
  return frame;
}

VideoFilterStack SampleStack() {
  VideoFilterStack stack;
  stack.operation_count = 1;
  stack.operations.at(0) = {
      .kind = VideoFilterKind::kBrightness, .amount = 0.5F, .colour = {}};
  stack.effect.name = kSampleEffectName;
  return stack;
}

AmbientFilterPass EffectPass(const std::shared_ptr<const AmbientEffect>& effect,
                             const VideoFilterStack& stack,
                             const VideoColour& backdrop, PixelSize size) {
  const std::vector<AmbientFilterPass> passes =
      PlanAmbientFilter(stack, backdrop, size, size, effect);
  EXPECT_EQ(passes.size(), 1U);
  EXPECT_TRUE(!passes.empty() && passes.back().effect.has_value());
  return passes.empty() ? AmbientFilterPass{} : passes.back();
}

class AmbientEffectGoldenTest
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

  void Show(const TestFrame& frame, const VideoFilterStack& stack) {
    Present(&frame, stack);
    Settle(stack);
  }

  void ExpectLetterbox(const Rgb8& expected, const char* what) {
    const absl::StatusOr<RgbaImage> image = presenter_->ReadbackTarget();
    ASSERT_TRUE(image.ok()) << image.status();
    const size_t offset = Offset(image->size, kColumn, kLetterboxRow);
    EXPECT_LE(std::abs(image->pixels.at(offset) - expected.red), kTolerance)
        << what;
    EXPECT_LE(std::abs(image->pixels.at(offset + 1) - expected.green),
              kTolerance)
        << what;
    EXPECT_LE(std::abs(image->pixels.at(offset + 2) - expected.blue),
              kTolerance)
        << what;
  }

  RgbaImage Filter(const RgbaImage& input,
                   const std::vector<AmbientFilterPass>& passes) {
    absl::StatusOr<RgbaImage> output = presenter_->FilterImage(input, passes);
    EXPECT_TRUE(output.ok()) << output.status();
    return output.ok() ? *output : Uniform(input.size, Rgb8{});
  }

  int64_t now_ns_ = 1'000'000'000;
  std::unique_ptr<OffscreenPresenter> presenter_;
};

TEST_P(AmbientEffectGoldenTest, ARegisteredEffectDrawsInsteadOfItsFallback) {
  presenter_->Get().SetAmbientEffects({MakeSampleEffect()});
  const TestFrame frame = OrangeFrame();
  Show(frame, SampleStack());
  ExpectLetterbox(kSwapped, "the effect swaps red and blue");
}

TEST_P(AmbientEffectGoldenTest, WithoutARegistrationTheFallbackDraws) {
  const TestFrame frame = OrangeFrame();
  Show(frame, SampleStack());
  ExpectLetterbox(kDimmed, "the fallback halves the brightness");
}

TEST_P(AmbientEffectGoldenTest, ThemeParametersReachTheirDeclaredSlots) {
  presenter_->Get().SetAmbientEffects({MakeSampleEffect()});
  const TestFrame frame = OrangeFrame();
  VideoFilterStack stack = SampleStack();
  stack.effect.parameters = {{.name = "gain", .value = 0.5F},
                             {.name = "swap", .value = 0.0F}};
  Show(frame, stack);
  ExpectLetterbox(kDimmed, "the gain is the second declared parameter");
}

TEST_P(AmbientEffectGoldenTest, AnUndeclaredParameterDrawsTheFallback) {
  presenter_->Get().SetAmbientEffects({MakeSampleEffect()});
  const TestFrame frame = OrangeFrame();
  VideoFilterStack stack = SampleStack();
  stack.effect.parameters = {{.name = "tilt", .value = 1.0F}};
  Show(frame, stack);
  ExpectLetterbox(kDimmed, "an unknown parameter keeps the fallback");
}

TEST_P(AmbientEffectGoldenTest, AShaderThatDoesNotBuildDrawsTheFallback) {
  const std::shared_ptr<AmbientEffect> broken = MakeSampleEffect();
  const std::string text = "this is not a shader";
  broken->msl.assign(text.begin(), text.end());
  broken->spirv.assign(text.begin(), text.end());
  presenter_->Get().SetAmbientEffects({broken});
  const TestFrame frame = OrangeFrame();
  Show(frame, SampleStack());
  ExpectLetterbox(kDimmed, "a shader that fails to build keeps the fallback");
  Settle(SampleStack());
  ExpectLetterbox(kDimmed, "and stays on the fallback");
}

TEST_P(AmbientEffectGoldenTest, ARegistrationRefiltersThePausedPicture) {
  const TestFrame frame = OrangeFrame();
  Show(frame, SampleStack());
  ExpectLetterbox(kDimmed, "the fallback draws first");

  presenter_->Get().SetAmbientEffects({MakeSampleEffect()});
  Settle(SampleStack());
  ExpectLetterbox(kSwapped, "the effect draws once it is registered");

  presenter_->Get().SetAmbientEffects({});
  Settle(SampleStack());
  ExpectLetterbox(kDimmed, "and the fallback returns when it is removed");
}

TEST_P(AmbientEffectGoldenTest, TheEffectReceivesTheExtentAndTheBackdrop) {
  const std::shared_ptr<const AmbientEffect> effect = MakeSampleEffect();
  const PixelSize size = testing::Size(8, 4);
  VideoFilterStack stack = SampleStack();
  stack.effect.parameters = {{.name = "split", .value = 0.5F},
                             {.name = "fade", .value = 1.0F}};
  const RgbaImage output =
      Filter(Uniform(size, kOrange), {EffectPass(effect, stack, kFill, size)});
  ASSERT_EQ(output.size, size);
  for (int32_t x = 0; x < size.width; ++x) {
    const size_t offset = Offset(size, x, 2);
    const Rgb8 expected =
        x < size.width / 2
            ? Rgb8{.red = kFill.red, .green = kFill.green, .blue = kFill.blue}
            : kOrange;
    EXPECT_NEAR(output.pixels.at(offset), expected.red, 1) << x;
    EXPECT_NEAR(output.pixels.at(offset + 1), expected.green, 1) << x;
    EXPECT_NEAR(output.pixels.at(offset + 2), expected.blue, 1) << x;
    EXPECT_EQ(output.pixels.at(offset + 3), 255) << x;
  }
}

TEST_P(AmbientEffectGoldenTest, EffectCoordinatesStartAtTheTopOfThePicture) {
  const PixelSize size = testing::Size(8, 64);
  RgbaImage input = Uniform(size, {.red = 200, .green = 0, .blue = 0});
  for (int32_t y = 0; y < size.height; ++y) {
    const auto green = static_cast<uint8_t>((4 * y) + 2);
    for (int32_t x = 0; x < size.width; ++x) {
      input.pixels.at(Offset(size, x, y) + 1) = green;
    }
  }

  const RgbaImage output = Filter(
      input, {EffectPass(MakeSampleEffect(), SampleStack(), kRaw, size)});
  ASSERT_EQ(output.size, size);
  EXPECT_NEAR(output.pixels.at(Offset(size, 4, 32) + 2), 200, 2);
  EXPECT_NEAR(output.pixels.at(Offset(size, 4, 0) + 1), 2, 2);
  EXPECT_NEAR(output.pixels.at(Offset(size, 4, 32) + 1), 130, 2);
  EXPECT_NEAR(output.pixels.at(Offset(size, 4, 63) + 1), 254, 2);
}

TEST_P(AmbientEffectGoldenTest, TheEffectReadsTheBlurOnlyWhenItAsksForIt) {
  const PixelSize size = testing::Size(128, 64);
  RgbaImage input = Uniform(size, Rgb8{});
  for (int32_t y = 0; y < size.height; ++y) {
    for (int32_t x = size.width / 2; x < size.width; ++x) {
      input.pixels.at(Offset(size, x, y)) = 200;
    }
  }
  VideoFilterStack stack = SampleStack();
  stack.blur_percent = 5.0F;
  stack.effect.parameters = {{.name = "swap", .value = 0.0F}};

  const std::shared_ptr<AmbientEffect> sharp = MakeSampleEffect();
  const RgbaImage unblurred =
      Filter(input, PlanAmbientFilter(stack, kRaw, size, size, sharp));
  EXPECT_EQ(unblurred.pixels.at(Offset(size, 61, 32)), 0);
  EXPECT_EQ(unblurred.pixels.at(Offset(size, 66, 32)), 200);

  const std::shared_ptr<AmbientEffect> soft = MakeSampleEffect();
  soft->blur = true;
  const RgbaImage blurred =
      Filter(input, PlanAmbientFilter(stack, kRaw, size, size, soft));
  ASSERT_EQ(blurred.size, size);
  EXPECT_GT(blurred.pixels.at(Offset(size, 61, 32)), 20);
  EXPECT_LT(blurred.pixels.at(Offset(size, 66, 32)), 180);
  EXPECT_NEAR(blurred.pixels.at(Offset(size, 4, 32)), 0, 1);
  EXPECT_NEAR(blurred.pixels.at(Offset(size, 123, 32)), 200, 1);
}

INSTANTIATE_TEST_SUITE_P(Backends, AmbientEffectGoldenTest,
                         ::testing::ValuesIn(testing::AvailableBackends()),
                         ::testing::PrintToStringParamName());

}
}
