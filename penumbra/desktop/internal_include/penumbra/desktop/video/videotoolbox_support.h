#ifndef PENUMBRA_DESKTOP_VIDEO_VIDEOTOOLBOX_SUPPORT_H_
#define PENUMBRA_DESKTOP_VIDEO_VIDEOTOOLBOX_SUPPORT_H_

#include <string_view>

#include "absl/status/statusor.h"
#include "penumbra/desktop/decoder_probe.h"
#include "penumbra/desktop/ffmpeg_frame.h"
#include "penumbra/desktop/software_decoder_probe.h"
#include "penumbra/interface/stream_info.h"

namespace penumbra::desktop {

class VideoToolboxProbe final : public DecoderProbe {
 public:
  [[nodiscard]] absl::StatusOr<bool> IsCompiledIn(
      std::string_view decoder_name) const override;
  [[nodiscard]] bool IsHardwareDecodeSupported(CodecId codec) const override;

 private:
  SoftwareDecoderProbe software_;
};

[[nodiscard]] HardwareFrameWrapper CoreVideoFrameWrapper();

}

#endif
