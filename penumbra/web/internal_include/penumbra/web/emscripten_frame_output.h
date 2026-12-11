#ifndef PENUMBRA_WEB_EMSCRIPTEN_FRAME_OUTPUT_H_
#define PENUMBRA_WEB_EMSCRIPTEN_FRAME_OUTPUT_H_

#include <memory>

#include "penumbra/web/webcodecs/frame_output.h"

namespace penumbra::web {

[[nodiscard]] std::shared_ptr<FrameOutput> ClaimEmscriptenFrameOutput();

}

#endif
