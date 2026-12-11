#include "penumbra/desktop/video/hardware_decode.h"

#include <memory>

#include "penumbra/desktop/decoder_probe.h"
#include "penumbra/desktop/ffmpeg_frame.h"
#include "penumbra/desktop/software_decoder_probe.h"
#include "penumbra/desktop/video/presenter.h"
#include "penumbra/interface/decoder_types.h"

namespace penumbra::desktop {

std::shared_ptr<const DecoderProbe> MakeDecoderProbe() {
  return std::make_shared<SoftwareDecoderProbe>();
}

bool HardwareDecodeOffered(
    [[maybe_unused]] HardwarePreference preference,
    [[maybe_unused]] const PresenterCapabilities& presenter) {
  return false;
}

HardwareFrameWrapper MakeHardwareFrameWrapper() { return {}; }

}
