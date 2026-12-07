#ifndef PENUMBRA_WEB_EMSCRIPTEN_MEDIA_OUTPUT_H_
#define PENUMBRA_WEB_EMSCRIPTEN_MEDIA_OUTPUT_H_

#include <memory>

#include "penumbra/web/port/web_port.h"

namespace penumbra::web {

[[nodiscard]] std::shared_ptr<MediaOutput> ClaimEmscriptenMediaOutput();

}

#endif
