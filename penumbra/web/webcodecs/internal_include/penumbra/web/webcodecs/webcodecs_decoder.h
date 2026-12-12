#ifndef PENUMBRA_WEB_WEBCODECS_WEBCODECS_DECODER_H_
#define PENUMBRA_WEB_WEBCODECS_WEBCODECS_DECODER_H_

#include <cstddef>
#include <memory>
#include <vector>

#include "absl/status/statusor.h"
#include "penumbra/interface/components.h"
#include "penumbra/interface/decoder_types.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/web/webcodecs/frame_output.h"

namespace penumbra::web {

inline constexpr size_t kMaxChunksInFlight = 4;

[[nodiscard]] std::vector<DecoderCandidate> GetWebCodecsCandidates(
    StreamType type, const DecoderSettings& settings);

[[nodiscard]] absl::StatusOr<std::unique_ptr<Decoder>> CreateWebCodecsDecoder(
    std::shared_ptr<FrameOutput> output, const DecoderCandidate& candidate,
    const StreamConfig& config, SeekTicket ticket,
    std::shared_ptr<DecoderCallbacks> callbacks);

}

#endif
