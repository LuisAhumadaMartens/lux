#ifndef PENUMBRA_WEB_MSE_MP4_FRAGMENT_MUXER_H_
#define PENUMBRA_WEB_MSE_MP4_FRAGMENT_MUXER_H_

#include <memory>

#include "penumbra/web/mse/fragment_muxer.h"

namespace penumbra::web {

[[nodiscard]] std::shared_ptr<FragmentMuxerFactory>
CreateMp4FragmentMuxerFactory();

}

#endif
