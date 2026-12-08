#include "penumbra/web/webcodecs/frame_output.h"

#include <cstdint>
#include <memory>
#include <utility>

#include "penumbra/interface/decoded_frame.h"

namespace penumbra::web {

VideoFrameHandle::VideoFrameHandle(std::shared_ptr<FrameOutput> output,
                                   uint32_t frame)
    : output_(std::move(output)), frame_(frame) {}

VideoFrameHandle::~VideoFrameHandle() {
  if (output_ != nullptr) {
    output_->CloseFrame(frame_);
  }
}

std::shared_ptr<const void> MakeFrameStorage(
    std::shared_ptr<FrameOutput> output, uint32_t frame) {
  return std::make_shared<const VideoFrameHandle>(std::move(output), frame);
}

const VideoFrameHandle* FrameHandleOf(const DecodedVideoFrame& frame) {
  if (frame.format != PixelFormat::kOpaque) {
    return nullptr;
  }
  return static_cast<const VideoFrameHandle*>(frame.storage.get());
}

}
