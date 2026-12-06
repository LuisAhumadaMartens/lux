#include "umbra/pipeline/hls_index_resolver.h"

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "penumbra/interface/shared_bytes.h"
#include "umbra/fetch/fetch_types.h"
#include "umbra/manifest/hls_parser.h"
#include "umbra/manifest/segment_index.h"

namespace umbra::pipeline {
namespace {

class HlsIndexResolver final : public fetch::IndexResolver {
 public:
  absl::StatusOr<std::shared_ptr<const manifest::SegmentIndex>> ParseIndex(
      const manifest::IndexLocation& location, const std::string& url,
      const penumbra::SharedBytes& bytes) override {
    if (location.source != manifest::IndexLocation::Source::kHlsMediaPlaylist) {
      return absl::UnimplementedError("index location is not an HLS playlist");
    }
    if (url.empty()) {
      return absl::InvalidArgumentError("index URL is empty");
    }
    const std::span<const std::uint8_t> data = bytes.span();
    const std::string_view text(reinterpret_cast<const char*>(data.data()),
                                data.size());
    auto playlist =
        manifest::ParseHlsMediaPlaylist(text, {.base_uri = url,
                                               .query_parameters = {},
                                               .imported_variables = {},
                                               .strict = false,
                                               .warning_sink = {}});
    if (!playlist.ok()) {
      return playlist.status();
    }
    return std::move(playlist->index);
  }
};

}

std::shared_ptr<fetch::IndexResolver> CreateHlsIndexResolver() {
  return std::make_shared<HlsIndexResolver>();
}

}
