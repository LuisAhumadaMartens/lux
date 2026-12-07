#ifndef PENUMBRA_WEB_MSE_FRAGMENT_MUXER_H_
#define PENUMBRA_WEB_MSE_FRAGMENT_MUXER_H_

#include <memory>
#include <span>
#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/shared_bytes.h"
#include "penumbra/interface/stream_info.h"

namespace penumbra::web {

struct MuxedSegment {
  SharedBytes bytes;
  MediaTime start;
  MediaTime end;
  std::vector<MediaTime> random_access_points;
};

struct FragmentMuxerConfig {
  StreamInfo stream;
  TimeDelta decode_bias;
};

class FragmentMuxer {
 public:
  virtual ~FragmentMuxer() = default;
  [[nodiscard]] virtual const std::string& MimeType() const = 0;
  [[nodiscard]] virtual absl::StatusOr<SharedBytes> InitializationSegment() = 0;
  [[nodiscard]] virtual absl::StatusOr<MuxedSegment> MediaSegment(
      std::span<const EncodedSample> samples) = 0;
};

class FragmentMuxerFactory {
 public:
  virtual ~FragmentMuxerFactory() = default;
  [[nodiscard]] virtual absl::StatusOr<std::unique_ptr<FragmentMuxer>> Create(
      const FragmentMuxerConfig& config) = 0;
};

}

#endif
