#include "penumbra/web/webcodecs/output_path.h"

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <optional>
#include <string_view>
#include <variant>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/stream_info.h"

namespace penumbra::web {
namespace {

constexpr uint8_t kTransferPq = 16;
constexpr uint8_t kTransferHlg = 18;

bool IsMedia(const StreamPathSupport& stream) {
  return stream.type == StreamType::kAudio || stream.type == StreamType::kVideo;
}

bool Plays(const StreamPathSupport& stream, OutputPath path) {
  return path == OutputPath::kMse ? stream.mse : stream.webcodecs;
}

bool PlaysEvery(const std::vector<StreamPathSupport>& streams,
                OutputPath path) {
  return std::ranges::all_of(streams, [path](const StreamPathSupport& stream) {
    return Plays(stream, path);
  });
}

OutputPath Other(OutputPath path) {
  return path == OutputPath::kMse ? OutputPath::kWebCodecs : OutputPath::kMse;
}

absl::Status NoPath(const std::vector<StreamPathSupport>& streams,
                    std::optional<OutputPath> only) {
  for (const StreamPathSupport& stream : streams) {
    if (only.has_value() && !Plays(stream, *only)) {
      return absl::UnimplementedError(
          absl::StrCat("Media Source Extensions cannot play ",
                       StreamTypeName(stream.type), " track ", stream.track_id,
                       ", and this media plays only through them"));
    }
    if (!only.has_value() && !stream.mse && !stream.webcodecs) {
      return absl::UnimplementedError(absl::StrCat("no web output path plays ",
                                                   StreamTypeName(stream.type),
                                                   " track ", stream.track_id));
    }
  }
  return absl::UnimplementedError(
      "no single web output path plays every audio and video track");
}

std::optional<OutputPathReason> HardRule(
    const OutputPathInputs& inputs,
    const std::vector<StreamPathSupport>& streams) {
  if (std::ranges::any_of(streams, &StreamPathSupport::encrypted)) {
    return OutputPathReason::kEncrypted;
  }
  if (std::ranges::any_of(streams, [](const StreamPathSupport& stream) {
        return stream.type == StreamType::kVideo && stream.high_dynamic_range;
      })) {
    return OutputPathReason::kHighDynamicRange;
  }
  if (inputs.device_requires_mse) {
    return OutputPathReason::kDeviceRequiresMse;
  }
  return std::nullopt;
}

}

bool IsHighDynamicRange(const StreamInfo& info) {
  const auto* video = std::get_if<VideoInfo>(&info.format);
  if (video == nullptr) {
    return false;
  }
  return video->color.transfer == kTransferPq ||
         video->color.transfer == kTransferHlg ||
         video->dolby_vision.has_value();
}

StreamPathSupport DescribeStream(const StreamConfig& stream, bool mse,
                                 bool webcodecs) {
  return StreamPathSupport{
      .track_id = stream.info.track_id,
      .type = stream.info.type(),
      .encrypted = stream.encryption_scheme.has_value(),
      .high_dynamic_range = IsHighDynamicRange(stream.info),
      .mse = mse,
      .webcodecs = webcodecs};
}

absl::StatusOr<OutputPathPreference> ParseOutputPathPreference(
    std::string_view value) {
  if (value == "auto") {
    return OutputPathPreference::kAuto;
  }
  if (value == "mse") {
    return OutputPathPreference::kMse;
  }
  if (value == "webcodecs") {
    return OutputPathPreference::kWebCodecs;
  }
  return absl::InvalidArgumentError(
      absl::StrCat("unknown web output path preference: ", value));
}

absl::StatusOr<OutputPathChoice> SelectOutputPath(
    const OutputPathInputs& inputs) {
  std::vector<StreamPathSupport> streams;
  std::ranges::copy_if(inputs.streams, std::back_inserter(streams), IsMedia);
  if (streams.empty()) {
    return absl::InvalidArgumentError(
        "a web output path needs an audio or video track");
  }
  if (const auto rule = HardRule(inputs, streams); rule.has_value()) {
    if (!PlaysEvery(streams, OutputPath::kMse)) {
      return NoPath(streams, OutputPath::kMse);
    }
    return OutputPathChoice{
        .path = OutputPath::kMse,
        .reason = *rule,
        .preference_unavailable =
            inputs.preference == OutputPathPreference::kWebCodecs};
  }
  const OutputPath preferred =
      inputs.preference == OutputPathPreference::kWebCodecs
          ? OutputPath::kWebCodecs
          : OutputPath::kMse;
  if (PlaysEvery(streams, preferred)) {
    return OutputPathChoice{.path = preferred,
                            .reason = OutputPathReason::kPreferred,
                            .preference_unavailable = false};
  }
  if (PlaysEvery(streams, Other(preferred))) {
    return OutputPathChoice{
        .path = Other(preferred),
        .reason = OutputPathReason::kOnlyPathThatPlays,
        .preference_unavailable =
            inputs.preference != OutputPathPreference::kAuto};
  }
  return NoPath(streams, std::nullopt);
}

}
