#include "umbra/observability/evidence_format.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "absl/strings/str_cat.h"
#include "penumbra/interface/evidence.h"
#include "penumbra/interface/port_types.h"
#include "umbra/player/events.h"

namespace umbra::observability {
namespace {

using penumbra::EvidenceKind;
using penumbra::EvidenceRecord;
using penumbra::kEvidenceUnknown;

constexpr std::string_view kUnknownName = "unknown";

constexpr std::array<std::string_view, 14> kKindNames = {
    "port_attached",   "player_state",  "clock",
    "video_presented", "video_dropped", "video_displayed",
    "audio_rendered",  "audio_silence", "audio_skipped",
    "audio_latency",   "media_event",   "seek",
    "rendition",       "lost"};

constexpr std::array<std::string_view, 4> kPlayerStateNames = {
    "ready", "presenting", "end_of_stream", "starved"};

constexpr std::array<std::string_view, 3> kVideoDropReasonNames = {
    "late", "skipped_to_keyframe", "refused"};

constexpr std::array<std::string_view, 2> kAudioSilenceReasonNames = {
    "underrun", "gap"};

constexpr std::array<std::string_view, 2> kSeekModeNames = {"accurate", "fast"};

constexpr std::array<std::string_view, 33> kMediaEventNames = {
    "loadstart",
    "progress",
    "suspend",
    "abort",
    "error",
    "emptied",
    "stalled",
    "loadedmetadata",
    "loadeddata",
    "canplay",
    "canplaythrough",
    "playing",
    "waiting",
    "seeking",
    "seeked",
    "ended",
    "durationchange",
    "timeupdate",
    "play",
    "pause",
    "ratechange",
    "resize",
    "volumechange",
    "warning",
    "audiotrackadd",
    "audiotrackremove",
    "audiotrackschange",
    "videotrackadd",
    "videotrackremove",
    "videotrackschange",
    "texttrackadd",
    "texttrackremove",
    "texttrackschange"};

static_assert(static_cast<size_t>(EvidenceKind::kLost) + 1 ==
              kKindNames.size());
static_assert(static_cast<size_t>(penumbra::PlayerState::kStarved) + 1 ==
              kPlayerStateNames.size());
static_assert(static_cast<size_t>(player::EventType::kTextTracksChange) + 1 ==
              kMediaEventNames.size());

template <size_t N>
std::string_view NameAt(const std::array<std::string_view, N>& names,
                        size_t index) {
  return index < N ? names.at(index) : kUnknownName;
}

void AppendEscaped(std::string& out, std::string_view text) {
  constexpr std::string_view kHex = "0123456789abcdef";
  out.push_back('"');
  for (const char character : text) {
    const auto byte = static_cast<unsigned char>(character);
    if (character == '"' || character == '\\') {
      out.push_back('\\');
      out.push_back(character);
    } else if (byte < 0x20U) {
      out.append("\\u00");
      out.push_back(kHex.at(byte >> 4U));
      out.push_back(kHex.at(byte & 0x0FU));
    } else {
      out.push_back(character);
    }
  }
  out.push_back('"');
}

class Line {
 public:
  Line() : text_("{") {}

  void Text(std::string_view name, std::string_view value) {
    Key(name);
    AppendEscaped(text_, value);
  }

  void Number(std::string_view name, int64_t value) {
    Key(name);
    absl::StrAppend(&text_, value);
  }

  void Known(std::string_view name, int64_t value) {
    if (value != kEvidenceUnknown) {
      Number(name, value);
    }
  }

  [[nodiscard]] std::string Finish() && {
    text_.push_back('}');
    return std::move(text_);
  }

 private:
  void Key(std::string_view name) {
    if (text_.size() > 1) {
      text_.push_back(',');
    }
    AppendEscaped(text_, name);
    text_.push_back(':');
  }

  std::string text_;
};

void AppendStamp(Line& line, int64_t word) {
  const std::optional<penumbra::FrameStamp> stamp =
      penumbra::UnpackFrameStamp(word);
  if (stamp.has_value()) {
    line.Number("stream", stamp->stream);
    line.Number("frame", stamp->frame);
  }
}

void AppendVideo(Line& line, const EvidenceRecord& record) {
  line.Number("track", record.track_id);
  line.Known("pts_us", record.media_time_us);
  line.Known("clock_us", record.clock_time_us);
  line.Known("duration_us", record.duration_us);
  AppendStamp(line, record.value);
}

void AppendAudio(Line& line, const EvidenceRecord& record) {
  line.Number("track", record.track_id);
  line.Known("pts_us", record.media_time_us);
  line.Known("clock_us", record.clock_time_us);
  line.Known("duration_us", record.duration_us);
  line.Number("frames", record.count);
  line.Known("sample_rate", record.value);
}

void AppendDetail(Line& line, const EvidenceRecord& record) {
  switch (record.kind) {
    case EvidenceKind::kPortAttached:
      line.Known("port_api", record.value);
      break;
    case EvidenceKind::kPlayerState:
      line.Text("state", NameAt(kPlayerStateNames, record.detail));
      if (record.count != 0) {
        line.Number("track", record.track_id);
      }
      line.Known("clock_us", record.clock_time_us);
      break;
    case EvidenceKind::kClock:
      line.Known("clock_us", record.clock_time_us);
      line.Known("rate_millionths", record.value);
      break;
    case EvidenceKind::kVideoPresented:
      AppendVideo(line, record);
      break;
    case EvidenceKind::kVideoDropped:
      AppendVideo(line, record);
      line.Text("reason", NameAt(kVideoDropReasonNames, record.detail));
      break;
    case EvidenceKind::kVideoDisplayed:
      line.Number("track", record.track_id);
      line.Known("pts_us", record.media_time_us);
      break;
    case EvidenceKind::kAudioRendered:
    case EvidenceKind::kAudioSkipped:
      AppendAudio(line, record);
      break;
    case EvidenceKind::kAudioSilence:
      AppendAudio(line, record);
      line.Text("reason", NameAt(kAudioSilenceReasonNames, record.detail));
      break;
    case EvidenceKind::kAudioLatency:
      line.Number("track", record.track_id);
      line.Known("latency_us", record.duration_us);
      break;
    case EvidenceKind::kMediaEvent:
      line.Text("event", NameAt(kMediaEventNames, record.detail));
      line.Known("current_time_us", record.media_time_us);
      break;
    case EvidenceKind::kSeek:
      line.Text("mode", NameAt(kSeekModeNames, record.detail));
      line.Known("target_us", record.media_time_us);
      line.Known("resolved_us", record.value);
      break;
    case EvidenceKind::kRendition:
      line.Number("track", record.track_id);
      line.Known("pts_us", record.media_time_us);
      line.Number("index", record.count);
      line.Known("bitrate", record.value);
      break;
    case EvidenceKind::kLost:
      line.Number("count", record.count);
      break;
  }
}

}

std::string_view EvidenceKindName(EvidenceKind kind) {
  return NameAt(kKindNames, static_cast<size_t>(kind));
}

std::string FormatEvidenceHeader(const EvidenceHeader& header) {
  Line line;
  line.Number("schema", kEvidenceSchemaVersion);
  line.Text("kind", "header");
  line.Text("producer", header.producer);
  for (const auto& [name, value] : header.metadata) {
    if (name != "schema" && name != "kind" && name != "producer") {
      line.Text(name, value);
    }
  }
  return std::move(line).Finish();
}

std::string FormatEvidenceRecord(const EvidenceRecord& record) {
  Line line;
  line.Known("t", record.monotonic_ns);
  line.Text("kind", EvidenceKindName(record.kind));
  if (record.ticket != 0) {
    line.Number("ticket", static_cast<int64_t>(record.ticket));
  }
  AppendDetail(line, record);
  return std::move(line).Finish();
}

EvidenceRecord MediaEventEvidence(player::EventType event,
                                  int64_t current_time_us) {
  return {.kind = EvidenceKind::kMediaEvent,
          .detail = static_cast<uint8_t>(event),
          .track_id = 0,
          .ticket = 0,
          .monotonic_ns = kEvidenceUnknown,
          .media_time_us = current_time_us,
          .clock_time_us = kEvidenceUnknown,
          .duration_us = kEvidenceUnknown,
          .count = 0,
          .value = kEvidenceUnknown};
}

EvidenceRecord SeekEvidence(penumbra::SeekTicket ticket,
                            penumbra::EvidenceSeekMode mode, int64_t target_us,
                            int64_t resolved_us) {
  return {.kind = EvidenceKind::kSeek,
          .detail = static_cast<uint8_t>(mode),
          .track_id = 0,
          .ticket = ticket,
          .monotonic_ns = kEvidenceUnknown,
          .media_time_us = target_us,
          .clock_time_us = kEvidenceUnknown,
          .duration_us = kEvidenceUnknown,
          .count = 0,
          .value = resolved_us};
}

EvidenceRecord RenditionEvidence(penumbra::SeekTicket ticket, uint32_t track_id,
                                 int64_t media_time_us, int64_t index,
                                 int64_t bitrate) {
  return {.kind = EvidenceKind::kRendition,
          .detail = 0,
          .track_id = track_id,
          .ticket = ticket,
          .monotonic_ns = kEvidenceUnknown,
          .media_time_us = media_time_us,
          .clock_time_us = kEvidenceUnknown,
          .duration_us = kEvidenceUnknown,
          .count = index,
          .value = bitrate};
}

}
