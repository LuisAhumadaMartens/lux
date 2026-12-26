#include "penumbra/desktop/video/ambient_filter.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <memory>
#include <optional>
#include <sstream>
#include <string_view>
#include <variant>
#include <vector>

#include "penumbra/desktop/video/ambient_fill.h"
#include "penumbra/desktop/video/video_geometry.h"
#include "penumbra/interface/port_types.h"
#include "umbra/base/json.h"

namespace penumbra::desktop {
namespace {

using umbra::base::JsonValue;

constexpr VideoColour kBackdrop{
    .red = 255, .green = 0, .blue = 51, .alpha = 255};

PixelSize Size(int32_t width, int32_t height) {
  return PixelSize{.width = width, .height = height};
}

VideoFilterStack Blur(float percent) {
  VideoFilterStack stack;
  stack.blur_percent = percent;
  return stack;
}

VideoFilterStack Brightness(float amount) {
  VideoFilterStack stack;
  stack.operation_count = 1;
  stack.operations.at(0) = {.kind = VideoFilterKind::kBrightness,
                            .amount = amount};
  return stack;
}

std::shared_ptr<const AmbientEffect> Refraction(bool blur) {
  auto effect = std::make_shared<AmbientEffect>();
  effect->name = "cat.lux.effect.refraction";
  effect->parameters = {{.name = "strength", .value = 0.25F},
                        {.name = "scale", .value = 2.0F}};
  effect->blur = blur;
  effect->msl = {1};
  return effect;
}

VideoFilterStack Refracted(float blur_percent) {
  VideoFilterStack stack = Brightness(0.5F);
  stack.blur_percent = blur_percent;
  stack.effect.name = "cat.lux.effect.refraction";
  return stack;
}

AmbientFilterStage StageOf(const AmbientFilterPass& pass) {
  return static_cast<AmbientFilterStage>(
      static_cast<int>(pass.uniforms.stage_values.at(0)));
}

size_t Count(const std::vector<AmbientFilterPass>& passes,
             AmbientFilterStage stage) {
  return static_cast<size_t>(
      std::ranges::count_if(passes, [stage](const AmbientFilterPass& pass) {
        return StageOf(pass) == stage;
      }));
}

const JsonValue::Array& Items(const JsonValue& value) {
  static const JsonValue::Array kMissing;
  const auto* array = std::get_if<JsonValue::Array>(&value.value);
  EXPECT_NE(array, nullptr);
  return array == nullptr ? kMissing : *array;
}

const JsonValue& Field(const JsonValue& value, std::string_view key) {
  static const JsonValue kMissing;
  const JsonValue* found = value.Find(key);
  EXPECT_NE(found, nullptr) << key;
  return found == nullptr ? kMissing : *found;
}

double Number(const JsonValue& value) {
  const auto* number = std::get_if<umbra::base::JsonNumber>(&value.value);
  EXPECT_NE(number, nullptr);
  return number == nullptr ? 0.0 : number->AsDouble().value_or(0.0);
}

PixelSize SizeOf(const JsonValue& value) {
  const JsonValue::Array& sides = Items(value);
  return Size(static_cast<int32_t>(Number(sides.at(0))),
              static_cast<int32_t>(Number(sides.at(1))));
}

JsonValue Vectors() {
  const std::ifstream file(LUX_AMBIENT_VECTORS);
  std::stringstream text;
  text << file.rdbuf();
  auto parsed = umbra::base::ParseJson(text.str(), umbra::base::JsonLimits{});
  EXPECT_TRUE(parsed.ok()) << parsed.status();
  return parsed.ok() ? *parsed : JsonValue{};
}

TEST(AmbientFilterTest, TheWorkingSizeMatchesEverySharedVector) {
  const JsonValue vectors = Vectors();
  const JsonValue::Array& cases = Items(Field(vectors, "working_size"));
  ASSERT_FALSE(cases.empty());
  for (const JsonValue& item : cases) {
    const PixelSize box = SizeOf(Field(item, "box"));
    EXPECT_EQ(AmbientWorkingSize(box), SizeOf(Field(item, "working")))
        << box.width << "x" << box.height;
  }
}

TEST(AmbientFilterTest, TheBlurPlanMatchesEverySharedVector) {
  const JsonValue vectors = Vectors();
  const JsonValue::Array& cases = Items(Field(vectors, "blur"));
  ASSERT_FALSE(cases.empty());
  for (const JsonValue& item : cases) {
    const PixelSize box = SizeOf(Field(item, "box"));
    const auto percent = static_cast<float>(Number(Field(item, "percent")));
    SCOPED_TRACE(::testing::Message()
                 << box.width << "x" << box.height << " at " << percent << "%");
    const JsonValue::Array& levels = Items(Field(item, "levels"));
    const JsonValue::Array& sigma = Items(Field(item, "sigma"));
    const std::vector<AmbientFilterPass> passes = PlanAmbientFilter(
        Blur(percent), kBackdrop, AmbientWorkingSize(box), box);
    ASSERT_EQ(passes.size(), levels.size() + 2);
    for (size_t level = 1; level < levels.size(); ++level) {
      EXPECT_EQ(StageOf(passes.at(level - 1)), AmbientFilterStage::kResample);
      EXPECT_EQ(passes.at(level - 1).size, SizeOf(levels.at(level)));
    }
    for (size_t axis = 0; axis < 2; ++axis) {
      const AmbientFilterPass& pass = passes.at(levels.size() - 1 + axis);
      EXPECT_EQ(StageOf(pass), AmbientFilterStage::kBlur);
      EXPECT_EQ(pass.size, SizeOf(levels.back()));
      EXPECT_NEAR(pass.uniforms.stage_values.at(1),
                  static_cast<float>(Number(sigma.at(axis))), 1e-5F);
    }
  }
}

TEST(AmbientFilterTest, AnEmptyStackNeedsNoPass) {
  EXPECT_FALSE(FiltersAmbient(VideoFilterStack{}));
  EXPECT_TRUE(PlanAmbientFilter(VideoFilterStack{}, kBackdrop, Size(256, 144),
                                Size(1920, 1080))
                  .empty());
}

TEST(AmbientFilterTest, ColourOperationsShareOnePassAtTheWorkingSize) {
  VideoFilterStack stack = Brightness(0.5F);
  stack.operation_count = 2;
  stack.operations.at(1) = {
      .kind = VideoFilterKind::kTint,
      .amount = 0.25F,
      .colour = {.red = 0, .green = 255, .blue = 0, .alpha = 255}};
  const std::vector<AmbientFilterPass> passes =
      PlanAmbientFilter(stack, kBackdrop, Size(256, 144), Size(1920, 1080));
  ASSERT_EQ(passes.size(), 1U);
  EXPECT_EQ(StageOf(passes.front()), AmbientFilterStage::kColour);
  EXPECT_EQ(passes.front().size, Size(256, 144));
  const AmbientFilterUniforms& uniforms = passes.front().uniforms;
  EXPECT_EQ(uniforms.extent.at(0), 256.0F);
  EXPECT_EQ(uniforms.extent.at(1), 144.0F);
  EXPECT_EQ(uniforms.extent.at(2), 2.0F);
  EXPECT_EQ(uniforms.backdrop.at(0), 1.0F);
  EXPECT_FLOAT_EQ(uniforms.backdrop.at(2), 0.2F);
  EXPECT_EQ(uniforms.operations.at(0).at(0),
            static_cast<float>(VideoFilterKind::kBrightness));
  EXPECT_EQ(uniforms.operations.at(0).at(1), 0.5F);
  EXPECT_EQ(uniforms.operations.at(1).at(0),
            static_cast<float>(VideoFilterKind::kTint));
  EXPECT_EQ(uniforms.tints.at(1).at(1), 1.0F);
}

TEST(AmbientFilterTest, NeverReadsPastTheFixedOperationList) {
  VideoFilterStack stack;
  stack.operation_count = 200;
  EXPECT_EQ(
      AmbientColourPass(stack, kBackdrop, Size(1, 1)).uniforms.extent.at(2),
      static_cast<float>(kMaxVideoFilterOperations));
}

TEST(AmbientFilterTest, AWideBlurRunsDownsampledThenReturnsToTheWorkingSize) {
  const std::vector<AmbientFilterPass> passes = PlanAmbientFilter(
      Blur(10.0F), kBackdrop, Size(256, 144), Size(1920, 1080));
  ASSERT_EQ(passes.size(), 5U);
  EXPECT_EQ(StageOf(passes.at(0)), AmbientFilterStage::kResample);
  EXPECT_EQ(passes.at(0).size, Size(128, 72));
  EXPECT_EQ(StageOf(passes.at(1)), AmbientFilterStage::kResample);
  EXPECT_EQ(passes.at(1).size, Size(64, 36));
  EXPECT_EQ(StageOf(passes.at(2)), AmbientFilterStage::kBlur);
  EXPECT_FLOAT_EQ(passes.at(2).uniforms.stage_values.at(1), 3.6F);
  EXPECT_FLOAT_EQ(passes.at(2).uniforms.stage_values.at(2), 1.0F / 64.0F);
  EXPECT_EQ(passes.at(2).uniforms.stage_values.at(3), 0.0F);
  EXPECT_EQ(passes.at(2).uniforms.extent.at(3), 11.0F);
  EXPECT_EQ(StageOf(passes.at(3)), AmbientFilterStage::kBlur);
  EXPECT_EQ(passes.at(3).uniforms.stage_values.at(2), 0.0F);
  EXPECT_FLOAT_EQ(passes.at(3).uniforms.stage_values.at(3), 1.0F / 36.0F);
  EXPECT_EQ(StageOf(passes.at(4)), AmbientFilterStage::kColour);
  EXPECT_EQ(passes.at(4).size, Size(256, 144));
}

TEST(AmbientFilterTest, TheBlurIsMeasuredInBoxPixelsOnEachAxis) {
  const std::vector<AmbientFilterPass> passes = PlanAmbientFilter(
      Blur(1.0F), kBackdrop, Size(256, 128), Size(1024, 1024));
  ASSERT_EQ(Count(passes, AmbientFilterStage::kResample), 0U);
  ASSERT_EQ(Count(passes, AmbientFilterStage::kBlur), 2U);
  EXPECT_FLOAT_EQ(passes.at(0).uniforms.stage_values.at(1), 2.56F);
  EXPECT_FLOAT_EQ(passes.at(1).uniforms.stage_values.at(1), 1.28F);
}

TEST(AmbientFilterTest, ABlurBelowATexelIsNotDrawn) {
  const std::vector<AmbientFilterPass> passes = PlanAmbientFilter(
      Blur(0.1F), kBackdrop, Size(256, 144), Size(1920, 1080));
  ASSERT_EQ(passes.size(), 1U);
  EXPECT_EQ(StageOf(passes.front()), AmbientFilterStage::kColour);
}

TEST(AmbientFilterTest, EveryPlanStaysWithinTheWorkingImageAndThePassLimit) {
  for (const PixelSize box :
       {Size(1, 1), Size(1, 8192), Size(8192, 1), Size(8192, 8192),
        Size(7680, 4320), Size(320, 180)}) {
    const PixelSize working = AmbientWorkingSize(box);
    const std::vector<AmbientFilterPass> passes =
        PlanAmbientFilter(Blur(25.0F), kBackdrop, working, box);
    ASSERT_FALSE(passes.empty());
    EXPECT_LT(passes.size(), kAmbientMaxFilterPasses);
    for (const AmbientFilterPass& pass : passes) {
      EXPECT_GE(pass.size.width, 1);
      EXPECT_GE(pass.size.height, 1);
      EXPECT_LE(pass.size.width, working.width);
      EXPECT_LE(pass.size.height, working.height);
      if (StageOf(pass) == AmbientFilterStage::kBlur) {
        EXPECT_LE(pass.uniforms.stage_values.at(1), kAmbientMaxBlurSigma);
        EXPECT_GE(pass.uniforms.stage_values.at(1), kAmbientMinBlurSigma);
      }
    }
  }
}

class AmbientRefilterTest : public ::testing::Test {
 protected:
  AmbientPlan Advance(const VideoFilterStack& filter, VideoColour colour,
                      bool new_frame = false) {
    AmbientPresentation presentation;
    presentation.requested = true;
    presentation.source = 1;
    presentation.new_frame = new_frame;
    presentation.box = Size(320, 180);
    presentation.filter = filter;
    presentation.colour = colour;
    return fill_.Advance(presentation);
  }

  void Settle() { now_ns_ += 2 * kAmbientFadeInNs; }

  int64_t now_ns_ = 0;
  AmbientFill fill_{AmbientFillOptions{.conditions = {},
                                       .clock_ns = [this] { return now_ns_; }}};
};

TEST_F(AmbientRefilterTest, AChangedStackSamplesThePausedPictureAgain) {
  ASSERT_TRUE(Advance(Brightness(0.5F), kBackdrop, true).sample.has_value());
  Settle();
  EXPECT_FALSE(Advance(Brightness(0.5F), kBackdrop).sample.has_value());
  Settle();
  const AmbientPlan changed = Advance(Brightness(0.75F), kBackdrop);
  EXPECT_TRUE(changed.sample.has_value());
  EXPECT_TRUE(changed.under.has_value());
  Settle();
  EXPECT_TRUE(Advance(VideoFilterStack{}, kBackdrop).sample.has_value());
}

TEST_F(AmbientRefilterTest, AChangeDuringAFadeWaitsForTheFadeToEnd) {
  ASSERT_TRUE(Advance(Brightness(0.5F), kBackdrop, true).sample.has_value());
  const AmbientPlan during = Advance(Brightness(0.75F), kBackdrop);
  EXPECT_FALSE(during.sample.has_value());
  EXPECT_TRUE(during.pending);
  Settle();
  EXPECT_TRUE(Advance(Brightness(0.75F), kBackdrop).sample.has_value());
}

TEST_F(AmbientRefilterTest, TheFillColourOnlyMattersToAFilteredPicture) {
  const VideoColour other{.red = 0, .green = 0, .blue = 0, .alpha = 255};
  ASSERT_TRUE(Advance(VideoFilterStack{}, kBackdrop, true).sample.has_value());
  Settle();
  EXPECT_FALSE(Advance(VideoFilterStack{}, other).sample.has_value());
  Settle();
  EXPECT_TRUE(Advance(Brightness(0.5F), other).sample.has_value());
  Settle();
  EXPECT_TRUE(Advance(Brightness(0.5F), kBackdrop).sample.has_value());
}

TEST(AmbientEffectTest, ARegisteredEffectReplacesTheColourPass) {
  const std::shared_ptr<const AmbientEffect> effect = Refraction(false);
  VideoFilterStack stack = Refracted(0.0F);
  stack.effect.parameters = {{.name = "scale", .value = 3.0F}};
  const std::vector<AmbientFilterPass> passes = PlanAmbientFilter(
      stack, kBackdrop, Size(256, 144), Size(1920, 1080), effect);
  ASSERT_EQ(passes.size(), 1U);
  ASSERT_TRUE(passes.front().effect.has_value());
  EXPECT_EQ(passes.front().effect->effect, effect);
  EXPECT_EQ(passes.front().size, Size(256, 144));
  const AmbientEffectUniforms& uniforms = passes.front().effect->uniforms;
  EXPECT_FLOAT_EQ(uniforms.extent.at(0), 256.0F);
  EXPECT_FLOAT_EQ(uniforms.extent.at(1), 144.0F);
  EXPECT_FLOAT_EQ(uniforms.extent.at(2), 1.0F / 256.0F);
  EXPECT_FLOAT_EQ(uniforms.extent.at(3), 1.0F / 144.0F);
  EXPECT_FLOAT_EQ(uniforms.backdrop.at(0), 1.0F);
  EXPECT_FLOAT_EQ(uniforms.backdrop.at(2), 0.2F);
  EXPECT_FLOAT_EQ(uniforms.parameters.at(0), 0.25F);
  EXPECT_FLOAT_EQ(uniforms.parameters.at(1), 3.0F);
  EXPECT_FLOAT_EQ(uniforms.parameters.at(2), 0.0F);
}

TEST(AmbientEffectTest, TheLeadingBlurRunsOnlyForAnEffectThatAsksForIt) {
  const VideoFilterStack stack = Refracted(25.0F);
  const std::vector<AmbientFilterPass> sharp = PlanAmbientFilter(
      stack, kBackdrop, Size(256, 144), Size(1920, 1080), Refraction(false));
  ASSERT_EQ(sharp.size(), 1U);
  EXPECT_TRUE(sharp.front().effect.has_value());

  const std::vector<AmbientFilterPass> blurred = PlanAmbientFilter(
      stack, kBackdrop, Size(256, 144), Size(1920, 1080), Refraction(true));
  const std::vector<AmbientFilterPass> built_in =
      PlanAmbientFilter(stack, kBackdrop, Size(256, 144), Size(1920, 1080));
  ASSERT_EQ(blurred.size(), built_in.size());
  EXPECT_EQ(Count(blurred, AmbientFilterStage::kBlur), 2U);
  for (size_t index = 0; index + 1 < blurred.size(); ++index) {
    EXPECT_FALSE(blurred.at(index).effect.has_value());
    EXPECT_EQ(blurred.at(index).size, built_in.at(index).size);
  }
  EXPECT_TRUE(blurred.back().effect.has_value());
  EXPECT_EQ(blurred.back().size, Size(256, 144));
}

TEST(AmbientEffectTest, AnEffectAddsNoPassBeyondTheBlurChainAndOneFinalPass) {
  for (const PixelSize box :
       {Size(1920, 1080), Size(1080, 1920), Size(1, 8192), Size(8192, 1)}) {
    const PixelSize working = AmbientWorkingSize(box);
    const std::vector<AmbientFilterPass> passes = PlanAmbientFilter(
        Refracted(25.0F), kBackdrop, working, box, Refraction(true));
    ASSERT_FALSE(passes.empty());
    ASSERT_LT(passes.size(), kAmbientMaxFilterPasses);
    EXPECT_EQ(std::ranges::count_if(passes,
                                    [](const AmbientFilterPass& pass) {
                                      return pass.effect.has_value();
                                    }),
              1);
    EXPECT_TRUE(passes.back().effect.has_value());
    for (const AmbientFilterPass& pass : passes) {
      EXPECT_LE(pass.size.width, working.width);
      EXPECT_LE(pass.size.height, working.height);
    }
  }
}

TEST(AmbientEffectTest, AParameterTheEffectDoesNotDeclareDrawsTheFallback) {
  VideoFilterStack stack = Refracted(0.0F);
  stack.effect.parameters = {{.name = "tilt", .value = 1.0F}};
  const std::vector<AmbientFilterPass> passes = PlanAmbientFilter(
      stack, kBackdrop, Size(256, 144), Size(1920, 1080), Refraction(false));
  ASSERT_EQ(passes.size(), 1U);
  EXPECT_FALSE(passes.front().effect.has_value());
  EXPECT_EQ(StageOf(passes.front()), AmbientFilterStage::kColour);
  EXPECT_FALSE(
      AmbientEffectValues(*Refraction(false), stack.effect).has_value());
}

TEST(AmbientEffectTest, AnEffectOfAnotherNameDrawsTheFallback) {
  VideoFilterStack stack = Refracted(0.0F);
  stack.effect.name = "cat.lux.effect.other";
  const std::vector<AmbientFilterPass> passes = PlanAmbientFilter(
      stack, kBackdrop, Size(256, 144), Size(1920, 1080), Refraction(false));
  ASSERT_EQ(passes.size(), 1U);
  EXPECT_FALSE(passes.front().effect.has_value());
}

TEST(AmbientEffectTest, AnEffectWithTooManyParametersDrawsTheFallback) {
  auto effect = std::make_shared<AmbientEffect>(*Refraction(false));
  effect->parameters.assign(kMaxVideoFilterEffectParameters + 1,
                            {.name = "extra", .value = 0.0F});
  const std::vector<AmbientFilterPass> passes = PlanAmbientFilter(
      Refracted(0.0F), kBackdrop, Size(256, 144), Size(1920, 1080), effect);
  ASSERT_EQ(passes.size(), 1U);
  EXPECT_FALSE(passes.front().effect.has_value());
}

TEST(AmbientEffectTest, EffectsAreFoundByNameAndAnEmptyNameFindsNone) {
  const std::shared_ptr<const AmbientEffect> effect = Refraction(false);
  const AmbientEffects effects = {nullptr, effect};
  EXPECT_EQ(FindAmbientEffect(effects, "cat.lux.effect.refraction"), effect);
  EXPECT_EQ(FindAmbientEffect(effects, "cat.lux.effect.other"), nullptr);
  EXPECT_EQ(FindAmbientEffect(effects, ""), nullptr);
}

}
}
