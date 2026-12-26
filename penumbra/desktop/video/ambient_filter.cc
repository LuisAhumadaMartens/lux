#include "penumbra/desktop/video/ambient_filter.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "penumbra/desktop/video/video_geometry.h"
#include "penumbra/interface/port_types.h"

namespace penumbra::desktop {
namespace {

constexpr float kMaxChannel = 255.0F;
constexpr float kRadiusInSigmas = 3.0F;
constexpr float kPercent = 100.0F;

std::array<float, 4> Normalised(const VideoColour& colour) {
  return {static_cast<float>(colour.red) / kMaxChannel,
          static_cast<float>(colour.green) / kMaxChannel,
          static_cast<float>(colour.blue) / kMaxChannel,
          static_cast<float>(colour.alpha) / kMaxChannel};
}

AmbientFilterPass StagePass(AmbientFilterStage stage, PixelSize size) {
  AmbientFilterPass pass;
  pass.size = size;
  pass.uniforms.stage_values.at(0) = static_cast<float>(stage);
  pass.uniforms.extent = {static_cast<float>(size.width),
                          static_cast<float>(size.height), 0.0F, 0.0F};
  return pass;
}

AmbientFilterPass BlurPass(PixelSize size, float sigma, float step_x,
                           float step_y) {
  AmbientFilterPass pass = StagePass(AmbientFilterStage::kBlur, size);
  pass.uniforms.stage_values.at(1) = sigma;
  pass.uniforms.stage_values.at(2) = step_x;
  pass.uniforms.stage_values.at(3) = step_y;
  pass.uniforms.extent.at(3) = std::ceil(kRadiusInSigmas * sigma);
  return pass;
}

int32_t Halved(int32_t side) { return std::max(1, side / 2); }

void AppendBlur(std::vector<AmbientFilterPass>& passes, float blur_percent,
                PixelSize working, PixelSize box) {
  if (!(blur_percent > 0.0F) || box.width <= 0 || box.height <= 0) {
    return;
  }
  const float box_sigma = blur_percent / kPercent *
                          static_cast<float>(std::min(box.width, box.height));
  const float sigma_x = box_sigma * static_cast<float>(working.width) /
                        static_cast<float>(box.width);
  const float sigma_y = box_sigma * static_cast<float>(working.height) /
                        static_cast<float>(box.height);
  PixelSize size = working;
  const auto level_sigma = [](float sigma, int32_t level, int32_t full) {
    return sigma * static_cast<float>(level) / static_cast<float>(full);
  };
  while (std::max(level_sigma(sigma_x, size.width, working.width),
                  level_sigma(sigma_y, size.height, working.height)) >
             kAmbientMaxBlurSigma &&
         (size.width > 1 || size.height > 1)) {
    size =
        PixelSize{.width = Halved(size.width), .height = Halved(size.height)};
    passes.push_back(StagePass(AmbientFilterStage::kResample, size));
  }
  const float horizontal = std::min(
      level_sigma(sigma_x, size.width, working.width), kAmbientMaxBlurSigma);
  const float vertical = std::min(
      level_sigma(sigma_y, size.height, working.height), kAmbientMaxBlurSigma);
  if (horizontal >= kAmbientMinBlurSigma) {
    passes.push_back(BlurPass(size, horizontal,
                              1.0F / static_cast<float>(size.width), 0.0F));
  }
  if (vertical >= kAmbientMinBlurSigma) {
    passes.push_back(
        BlurPass(size, vertical, 0.0F, 1.0F / static_cast<float>(size.height)));
  }
}

}

bool FiltersAmbient(const VideoFilterStack& stack) {
  return stack.blur_percent > 0.0F || stack.operation_count > 0;
}

AmbientFilterPass AmbientColourPass(const VideoFilterStack& stack,
                                    const VideoColour& backdrop,
                                    PixelSize size) {
  AmbientFilterPass pass = StagePass(AmbientFilterStage::kColour, size);
  const uint8_t count =
      std::min(stack.operation_count, kMaxVideoFilterOperations);
  pass.uniforms.extent.at(2) = static_cast<float>(count);
  pass.uniforms.backdrop = Normalised(backdrop);
  for (size_t index = 0; index < count; ++index) {
    const VideoFilterOperation& operation = stack.operations.at(index);
    pass.uniforms.operations.at(index) = {static_cast<float>(operation.kind),
                                          operation.amount, 0.0F, 0.0F};
    pass.uniforms.tints.at(index) = Normalised(operation.colour);
  }
  return pass;
}

std::shared_ptr<const AmbientEffect> FindAmbientEffect(
    const AmbientEffects& effects, std::string_view name) {
  if (name.empty()) {
    return nullptr;
  }
  const auto found = std::ranges::find_if(
      effects, [name](const std::shared_ptr<const AmbientEffect>& effect) {
        return effect != nullptr && effect->name == name;
      });
  return found == effects.end() ? nullptr : *found;
}

std::optional<std::array<float, kMaxVideoFilterEffectParameters>>
AmbientEffectValues(const AmbientEffect& effect,
                    const VideoFilterEffect& requested) {
  if (effect.parameters.size() > kMaxVideoFilterEffectParameters ||
      requested.name != effect.name) {
    return std::nullopt;
  }
  std::array<float, kMaxVideoFilterEffectParameters> values = {};
  for (size_t index = 0; index < effect.parameters.size(); ++index) {
    values.at(index) = effect.parameters.at(index).value;
  }
  for (const VideoFilterEffectParameter& parameter : requested.parameters) {
    const auto declared = std::ranges::find(effect.parameters, parameter.name,
                                            &AmbientEffectParameter::name);
    if (declared == effect.parameters.end()) {
      return std::nullopt;
    }
    values.at(static_cast<size_t>(
        std::distance(effect.parameters.begin(), declared))) = parameter.value;
  }
  return values;
}

std::vector<AmbientFilterPass> PlanAmbientFilter(
    const VideoFilterStack& stack, const VideoColour& backdrop,
    PixelSize working, PixelSize box,
    const std::shared_ptr<const AmbientEffect>& effect) {
  if (working.width <= 0 || working.height <= 0) {
    return {};
  }
  std::vector<AmbientFilterPass> passes;
  if (effect != nullptr) {
    if (const auto values = AmbientEffectValues(*effect, stack.effect)) {
      if (effect->blur) {
        AppendBlur(passes, stack.blur_percent, working, box);
      }
      AmbientFilterPass pass;
      pass.size = working;
      pass.effect = AmbientEffectPass{
          .effect = effect,
          .uniforms = {.extent = {static_cast<float>(working.width),
                                  static_cast<float>(working.height),
                                  1.0F / static_cast<float>(working.width),
                                  1.0F / static_cast<float>(working.height)},
                       .backdrop = Normalised(backdrop),
                       .parameters = *values}};
      passes.push_back(std::move(pass));
      return passes;
    }
  }
  if (!FiltersAmbient(stack)) {
    return {};
  }
  AppendBlur(passes, stack.blur_percent, working, box);
  passes.push_back(AmbientColourPass(stack, backdrop, working));
  return passes;
}

}
