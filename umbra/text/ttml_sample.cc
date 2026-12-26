#include "umbra/text/ttml_sample.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "absl/strings/str_cat.h"

namespace umbra::text {
namespace {

constexpr std::string_view kPngSignature("\x89PNG\r\n\x1a\n", 8);
constexpr std::array<std::string_view, 2> kImageReferencePrefixes = {
    "urn:mpeg:14496-30:subs:", "urn:mpeg:14496-30:"};
constexpr std::size_t kChunkFieldBytes = 4;
constexpr std::size_t kChunkOverheadBytes = 3 * kChunkFieldBytes;

std::uint32_t BigEndian(std::string_view bytes) {
  std::uint32_t value = 0;
  for (const char byte : bytes) {
    value = (value << 8U) | static_cast<std::uint8_t>(byte);
  }
  return value;
}

std::optional<std::size_t> PngLength(std::string_view bytes) {
  if (!bytes.starts_with(kPngSignature)) {
    return std::nullopt;
  }
  std::size_t position = kPngSignature.size();
  while (bytes.size() - position >= kChunkOverheadBytes) {
    const std::uint32_t length =
        BigEndian(bytes.substr(position, kChunkFieldBytes));
    if (length > bytes.size() - position - kChunkOverheadBytes) {
      break;
    }
    const std::string_view type =
        bytes.substr(position + kChunkFieldBytes, kChunkFieldBytes);
    position += kChunkOverheadBytes + length;
    if (type == "IEND") {
      return position;
    }
  }
  return std::nullopt;
}

}

TtmlSample SplitTtmlSample(std::string_view sample, std::size_t max_images) {
  TtmlSample split{.document = sample, .images = {}};
  const std::size_t first = sample.find(kPngSignature);
  if (first == std::string_view::npos) {
    return split;
  }
  split.document = sample.substr(0, first);
  std::string_view rest = sample.substr(first);
  for (std::size_t index = 1; index <= max_images; ++index) {
    const std::optional<std::size_t> length = PngLength(rest);
    if (!length.has_value()) {
      break;
    }
    for (const std::string_view prefix : kImageReferencePrefixes) {
      split.images.emplace(absl::StrCat(prefix, index),
                           std::string(rest.substr(0, *length)));
    }
    rest.remove_prefix(*length);
  }
  return split;
}

}
