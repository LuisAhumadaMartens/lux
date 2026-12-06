#ifndef UMBRA_SOURCE_CMCD_H_
#define UMBRA_SOURCE_CMCD_H_

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace umbra::source {

inline constexpr std::int64_t kCmcdMaxInteger = 999999999999999;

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

enum class CmcdStreamType { kLive, kVod };

struct CmcdData {
  std::optional<CmcdObjectType> object_type;
  std::optional<std::int64_t> bitrate_kbps;
  std::optional<std::int64_t> duration_ms;
  std::optional<std::int64_t> buffer_length_ms;
  std::optional<std::int64_t> measured_throughput_kbps;
  std::optional<std::int64_t> top_bitrate_kbps;
  std::optional<std::int64_t> deadline_ms;
  std::optional<std::int64_t> playback_rate_milli;
  std::optional<std::int64_t> requested_max_throughput_kbps;
  std::optional<std::string> next_object_request;
  std::optional<std::string> next_range_request;
  bool buffer_starvation = false;
  bool startup = false;
  std::optional<std::string> session_id;
  std::optional<std::string> content_id;
  std::optional<CmcdStreamingFormat> streaming_format;
  std::optional<CmcdStreamType> stream_type;
};

[[nodiscard]] std::string NewCmcdSessionId();

using CmcdHeaders = std::vector<std::pair<std::string, std::string>>;

[[nodiscard]] absl::StatusOr<CmcdHeaders> SerializeCmcdHeaders(
    const CmcdData& data);
[[nodiscard]] absl::StatusOr<std::string> SerializeCmcdQuery(
    const CmcdData& data);
[[nodiscard]] absl::Status AddCmcdQuery(std::string& url,
                                        const std::string& cmcd);
[[nodiscard]] absl::StatusOr<std::string> RemoveInjectedCmcdQuery(
    std::string url, const std::string& cmcd);

}

#endif
