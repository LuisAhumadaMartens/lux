#ifndef UMBRA_CODEC_PSSH_H_
#define UMBRA_CODEC_PSSH_H_

#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include "absl/status/statusor.h"
#include "penumbra/interface/shared_bytes.h"

namespace umbra::codec {

struct ProtectionSystemHeader {
  uint8_t version = 0;
  std::array<uint8_t, 16> system_id{};
  std::vector<std::array<uint8_t, 16>> key_ids;
  penumbra::SharedBytes data;
  penumbra::SharedBytes payload;
};

[[nodiscard]] absl::StatusOr<ProtectionSystemHeader>
ParseProtectionSystemHeader(std::span<const uint8_t> payload);

}

#endif
