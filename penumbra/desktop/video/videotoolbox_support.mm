#include "penumbra/desktop/video/videotoolbox_support.h"

#import <CoreMedia/CMFormatDescription.h>
#import <VideoToolbox/VTDecompressionSession.h>

#include <memory>
#include <string_view>
#include <utility>

#include "absl/status/statusor.h"
#include "penumbra/desktop/decoder_probe.h"
#include "penumbra/desktop/ffmpeg_frame.h"
#include "penumbra/desktop/video/core_video_surface.h"
#include "penumbra/desktop/video/hardware_decode.h"
#include "penumbra/desktop/video/presenter.h"
#include "penumbra/desktop/video/surface_path.h"
#include "penumbra/interface/decoder_types.h"
#include "penumbra/interface/stream_info.h"

extern "C" {
#include "libavcodec/avcodec.h"
#include "libavcodec/codec.h"
#include "libavutil/hwcontext.h"
}

namespace penumbra::desktop {
namespace {

const char* FfmpegDecoderName(CodecId codec) {
  switch (codec) {
    case CodecId::kH264:
      return "h264";
    case CodecId::kHevc:
      return "hevc";
    default:
      return nullptr;
  }
}

CMVideoCodecType VideoToolboxCodecType(CodecId codec) {
  return codec == CodecId::kH264 ? kCMVideoCodecType_H264 : kCMVideoCodecType_HEVC;
}

bool FfmpegOffersVideoToolbox(const char* name) {
  const AVCodec* codec = avcodec_find_decoder_by_name(name);
  if (codec == nullptr) {
    return false;
  }
  for (int index = 0;; ++index) {
    const AVCodecHWConfig* config = avcodec_get_hw_config(codec, index);
    if (config == nullptr) {
      return false;
    }
    if (config->device_type == AV_HWDEVICE_TYPE_VIDEOTOOLBOX &&
        (config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) != 0) {
      return true;
    }
  }
}

}

absl::StatusOr<bool> VideoToolboxProbe::IsCompiledIn(std::string_view decoder_name) const {
  return software_.IsCompiledIn(decoder_name);
}

bool VideoToolboxProbe::IsHardwareDecodeSupported(CodecId codec) const {
  const char* name = FfmpegDecoderName(codec);
  return name != nullptr && FfmpegOffersVideoToolbox(name) &&
         VTIsHardwareDecodeSupported(VideoToolboxCodecType(codec)) != 0;
}

HardwareFrameWrapper CoreVideoFrameWrapper() {
  return [](void* pixel_buffer) -> absl::StatusOr<std::shared_ptr<const void>> {
    absl::StatusOr<std::shared_ptr<const CoreVideoSurface>> surface =
        CoreVideoSurface::Create(pixel_buffer);
    if (!surface.ok()) {
      return surface.status();
    }
    return MakeOpaqueStorage(*std::move(surface));
  };
}

std::shared_ptr<const DecoderProbe> MakeDecoderProbe() {
  return std::make_shared<VideoToolboxProbe>();
}

bool HardwareDecodeOffered(HardwarePreference preference) {
  return AllowsHardwareCandidate(preference, CoreVideoPathFor(SdlGpuSurfaceCapabilities()));
}

HardwareFrameWrapper MakeHardwareFrameWrapper(HardwarePreference preference) {
  HardwareFrameWrapper wrapper;
  if (HardwareDecodeOffered(preference)) {
    wrapper = CoreVideoFrameWrapper();
  }
  return wrapper;
}

}
