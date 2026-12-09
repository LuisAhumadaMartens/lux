#ifndef PENUMBRA_DESKTOP_VIDEO_HARDWARE_DECODE_H_
#define PENUMBRA_DESKTOP_VIDEO_HARDWARE_DECODE_H_

#include <memory>

#include "penumbra/desktop/decoder_probe.h"
#include "penumbra/desktop/ffmpeg_frame.h"
#include "penumbra/desktop/video/presenter.h"
#include "penumbra/interface/decoder_types.h"

namespace penumbra::desktop {

[[nodiscard]] std::shared_ptr<const DecoderProbe> MakeDecoderProbe();

[[nodiscard]] bool HardwareDecodeOffered(
    HardwarePreference preference, const PresenterCapabilities& presenter);

[[nodiscard]] HardwareFrameWrapper MakeHardwareFrameWrapper();

}

#endif
