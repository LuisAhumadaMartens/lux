#ifndef UMBRA_SOURCE_CMCD_H_
#define UMBRA_SOURCE_CMCD_H_

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"

namespace umbra::source {

enum class CmcdObjectType {
  kManifest,
  kAudio,
  kVideo,
  kMuxedAudioVideo,
  kInitialization,
  kCaption,
  kTimedText,
  kKey,
  kOther,
};

enum class CmcdStreamingFormat { kDash, kHls, kSmooth, kOther };

struct CmcdData {
  std::optional<CmcdObjectType> object_type;
  std::optional<std::int64_t> bitrate_kbps;
  std::optional<std::int64_t> buffer_length_ms;
  bool startup = false;
  std::optional<std::string> session_id;
  std::optional<std::string> content_id;
  std::optional<CmcdStreamingFormat> streaming_format;
};

using CmcdHeaders = std::vector<std::pair<std::string, std::string>>;

[[nodiscard]] absl::StatusOr<CmcdHeaders> SerializeCmcdHeaders(
    const CmcdData& data);
[[nodiscard]] absl::StatusOr<std::string> SerializeCmcdQuery(
    const CmcdData& data);

}

#endif
