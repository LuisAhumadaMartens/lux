#ifndef PENUMBRA_WEB_WEBCODECS_CODEC_CONFIGURATION_H_
#define PENUMBRA_WEB_WEBCODECS_CODEC_CONFIGURATION_H_

#include <optional>
#include <string>

#include "absl/status/statusor.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/web/webcodecs/frame_output.h"

namespace penumbra::web {

[[nodiscard]] std::optional<std::string> WebCodecsCodecString(
    const StreamInfo& info);

[[nodiscard]] absl::StatusOr<CodecConfiguration> MakeCodecConfiguration(
    const StreamInfo& info, HardwareAcceleration acceleration);

}

#endif
