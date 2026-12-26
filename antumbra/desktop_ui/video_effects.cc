#include "lux/desktop_ui/video_effects.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <memory>
#include <utility>

#include "lux/desktop_ui/desktop_window.h"
#include "penumbra/desktop/video/ambient_filter.h"
#include "penumbra/interface/port_types.h"
#include "umbra/theme/effect_names.h"

namespace lux::desktop_ui {
namespace {

bool HasValidParameters(const VideoEffect& effect) {
  if (effect.parameters.size() > penumbra::kMaxVideoFilterEffectParameters) {
    return false;
  }
  for (auto parameter = effect.parameters.begin();
       parameter != effect.parameters.end(); ++parameter) {
    if (!umbra::theme::IsEffectParameterName(parameter->name) ||
        !std::isfinite(parameter->value) ||
        std::ranges::find(effect.parameters.begin(), parameter, parameter->name,
                          &VideoEffectParameter::name) != parameter) {
      return false;
    }
  }
  return true;
}

}

VideoEffectStatus CheckVideoEffect(const VideoEffect& effect) {
  if (!umbra::theme::IsEffectName(effect.name)) {
    return VideoEffectStatus::kInvalidName;
  }
  if (!HasValidParameters(effect)) {
    return VideoEffectStatus::kInvalidParameters;
  }
  if (effect.passes != kVideoEffectPasses) {
    return VideoEffectStatus::kUnsupportedPasses;
  }
  if (effect.spirv.empty() && effect.msl.empty()) {
    return VideoEffectStatus::kMissingShader;
  }
  return VideoEffectStatus::kRegistered;
}

VideoEffectStatus VideoEffectRegistry::Register(const VideoEffect& effect) {
  const VideoEffectStatus status = CheckVideoEffect(effect);
  if (status != VideoEffectStatus::kRegistered) {
    return status;
  }
  auto stored = std::make_shared<penumbra::desktop::AmbientEffect>();
  stored->name = effect.name;
  stored->blur = effect.blur;
  stored->spirv.assign(effect.spirv.begin(), effect.spirv.end());
  stored->msl.assign(effect.msl.begin(), effect.msl.end());
  for (const VideoEffectParameter& parameter : effect.parameters) {
    stored->parameters.push_back(
        {.name = parameter.name, .value = parameter.value});
  }
  std::erase_if(effects_, [&effect](const auto& registered) {
    return registered->name == effect.name;
  });
  effects_.push_back(std::move(stored));
  return status;
}

}
