#ifndef PENUMBRA_WEB_WEBCODECS_OUTPUT_PATH_H_
#define PENUMBRA_WEB_WEBCODECS_OUTPUT_PATH_H_

#include <cstdint>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/stream_info.h"

namespace penumbra::web {

enum class OutputPath : uint8_t { kMse, kWebCodecs };

enum class OutputPathPreference : uint8_t { kAuto, kMse, kWebCodecs };

enum class OutputPathReason : uint8_t {
  kEncrypted,
  kHighDynamicRange,
  kDeviceRequiresMse,
  kPreferred,
  kOnlyPathThatPlays,
};

struct StreamPathSupport {
  uint32_t track_id = 0;
  StreamType type = StreamType::kVideo;
  bool encrypted = false;
  bool high_dynamic_range = false;
  bool mse = false;
  bool webcodecs = false;
};

struct OutputPathInputs {
  OutputPathPreference preference = OutputPathPreference::kAuto;
  bool device_requires_mse = false;
  std::vector<StreamPathSupport> streams;
};

struct OutputPathChoice {
  OutputPath path = OutputPath::kMse;
  OutputPathReason reason = OutputPathReason::kPreferred;
  bool preference_unavailable = false;

  friend constexpr bool operator==(const OutputPathChoice&,
                                   const OutputPathChoice&) = default;
};

[[nodiscard]] bool IsHighDynamicRange(const StreamInfo& info);

[[nodiscard]] StreamPathSupport DescribeStream(const StreamConfig& stream,
                                               bool mse, bool webcodecs);

[[nodiscard]] absl::StatusOr<OutputPathPreference> ParseOutputPathPreference(
    std::string_view value);

[[nodiscard]] absl::StatusOr<OutputPathChoice> SelectOutputPath(
    const OutputPathInputs& inputs);

}

#endif
