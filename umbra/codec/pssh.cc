#include "umbra/codec/pssh.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "umbra/base/status.h"
#include "umbra/codec/reader_util.h"

namespace umbra::codec {

absl::StatusOr<ProtectionSystemHeader> ParseProtectionSystemHeader(
    std::span<const uint8_t> payload) {
  RecordReader reader(payload, "pssh");
  LUX_ASSIGN_OR_RETURN(const uint32_t version_and_flags, reader.U32());
  ProtectionSystemHeader header;
  header.version = static_cast<uint8_t>(version_and_flags >> 24);
  LUX_ASSIGN_OR_RETURN(const auto system_id,
                       reader.Take(header.system_id.size()));
  std::ranges::copy(system_id, header.system_id.begin());
  if (header.version > 1) {
    header.payload = penumbra::SharedBytes::Copy(payload);
    return header;
  }
  if ((version_and_flags & 0x00FFFFFFU) != 0) {
    return Corrupt("pssh flags are not zero");
  }
  if (header.version == 1) {
    LUX_ASSIGN_OR_RETURN(const uint32_t count, reader.U32());
    if (count > reader.remaining() / header.system_id.size()) {
      return Corrupt("pssh key IDs exceed the box");
    }
    header.key_ids.reserve(count);
    for (uint32_t index = 0; index < count; ++index) {
      std::array<uint8_t, 16> key_id{};
      LUX_ASSIGN_OR_RETURN(const auto bytes, reader.Take(key_id.size()));
      std::ranges::copy(bytes, key_id.begin());
      header.key_ids.push_back(key_id);
    }
  }
  LUX_ASSIGN_OR_RETURN(const uint32_t data_size, reader.U32());
  if (data_size != reader.remaining()) {
    return Corrupt("pssh data size does not match the box");
  }
  const size_t data_offset = reader.position();
  LUX_RETURN_IF_ERROR(reader.Skip(data_size));
  header.payload = penumbra::SharedBytes::Copy(payload);
  const auto data = header.payload.Slice(data_offset, data_size);
  if (!data.has_value()) {
    return absl::InternalError("pssh data slice is outside its payload");
  }
  header.data = *data;
  return header;
}

}
