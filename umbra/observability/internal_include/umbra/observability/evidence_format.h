#ifndef UMBRA_OBSERVABILITY_EVIDENCE_FORMAT_H_
#define UMBRA_OBSERVABILITY_EVIDENCE_FORMAT_H_

#include <map>
#include <string>
#include <string_view>

#include "penumbra/interface/evidence.h"
#include "penumbra/interface/port_types.h"
#include "umbra/player/events.h"

namespace umbra::observability {

inline constexpr int kEvidenceSchemaVersion = 1;

struct EvidenceHeader {
  std::string producer;
  std::map<std::string, std::string> metadata;
};

[[nodiscard]] std::string_view EvidenceKindName(penumbra::EvidenceKind kind);

[[nodiscard]] std::string FormatEvidenceHeader(const EvidenceHeader& header);

[[nodiscard]] std::string FormatEvidenceRecord(
    const penumbra::EvidenceRecord& record);

[[nodiscard]] penumbra::EvidenceRecord MediaEventEvidence(
    player::EventType event, int64_t current_time_us);

[[nodiscard]] penumbra::EvidenceRecord SeekEvidence(
    penumbra::SeekTicket ticket, penumbra::EvidenceSeekMode mode,
    int64_t target_us);

[[nodiscard]] penumbra::EvidenceRecord RenditionEvidence(uint32_t track_id,
                                                         int64_t media_time_us,
                                                         int64_t index,
                                                         int64_t bitrate);

}

#endif
