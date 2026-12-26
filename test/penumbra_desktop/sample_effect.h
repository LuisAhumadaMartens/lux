#ifndef TEST_PENUMBRA_DESKTOP_SAMPLE_EFFECT_H_
#define TEST_PENUMBRA_DESKTOP_SAMPLE_EFFECT_H_

#include <memory>
#include <string_view>

#include "penumbra/desktop/video/ambient_filter.h"
#include "penumbra/desktop/video/shader_blobs.h"

namespace penumbra::desktop {

const ShaderBinaries& SampleEffectFragmentShader();

namespace testing {

inline constexpr std::string_view kSampleEffectName = "cat.lux.effect.sample";

inline std::shared_ptr<AmbientEffect> MakeSampleEffect() {
  const ShaderBinaries& binaries = SampleEffectFragmentShader();
  auto effect = std::make_shared<AmbientEffect>();
  effect->name = kSampleEffectName;
  effect->parameters = {{.name = "swap", .value = 1.0F},
                        {.name = "gain", .value = 1.0F},
                        {.name = "fade", .value = 0.0F},
                        {.name = "split", .value = 1.0F}};
  effect->spirv.assign(binaries.spirv.begin(), binaries.spirv.end());
  effect->msl.assign(binaries.msl.begin(), binaries.msl.end());
  return effect;
}

}
}

#endif
