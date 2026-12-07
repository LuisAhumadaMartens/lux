#include "penumbra/desktop/video/overlay_frame.h"

#include <cmath>
#include <cstddef>
#include <cstdint>

#include "absl/status/status.h"
#include "penumbra/desktop/video/video_geometry.h"

namespace penumbra::desktop {
namespace {

bool Inside(const PixelRect& rect, const PixelSize& size) {
  return rect.x >= 0 && rect.y >= 0 && rect.width >= 0 && rect.height >= 0 &&
         static_cast<int64_t>(rect.x) + rect.width <= size.width &&
         static_cast<int64_t>(rect.y) + rect.height <= size.height;
}

absl::Status ValidateBatches(const OverlayFrame& frame,
                             const OverlayTargetInfo& target) {
  uint64_t next_vertex = 0;
  for (const OverlayBatch& batch : frame.batches) {
    if (batch.vertex_count == 0 ||
        batch.vertex_count % kOverlayVerticesPerTriangle != 0) {
      return absl::InvalidArgumentError(
          "An overlay batch must hold whole triangles");
    }
    if (batch.first_vertex < next_vertex) {
      return absl::InvalidArgumentError(
          "Overlay batches must not overlap or go backwards");
    }
    next_vertex =
        static_cast<uint64_t>(batch.first_vertex) + batch.vertex_count;
    if (next_vertex > frame.vertices.size()) {
      return absl::InvalidArgumentError(
          "An overlay batch reads past the vertices");
    }
    if (!Inside(batch.scissor, target.pixels)) {
      return absl::InvalidArgumentError("An overlay scissor leaves the target");
    }
  }
  return absl::OkStatus();
}

absl::Status ValidateAtlasUpdates(const OverlayFrame& frame) {
  for (const OverlayAtlasUpdate& update : frame.atlas_updates) {
    if (update.atlas_size.width <= 0 || update.atlas_size.height <= 0) {
      return absl::InvalidArgumentError("An overlay atlas has no size");
    }
    if (update.region.width <= 0 || update.region.height <= 0 ||
        !Inside(update.region, update.atlas_size)) {
      return absl::InvalidArgumentError(
          "An overlay atlas update leaves its atlas");
    }
    const size_t expected = static_cast<size_t>(update.region.width) *
                            static_cast<size_t>(update.region.height);
    if (update.coverage.size() != expected) {
      return absl::InvalidArgumentError(
          "An overlay atlas update has the wrong number of bytes");
    }
  }
  return absl::OkStatus();
}

}

absl::Status ValidateOverlayFrame(const OverlayFrame& frame,
                                  const OverlayTargetInfo& target) {
  if (target.pixels.width <= 0 || target.pixels.height <= 0 ||
      !(target.pixel_density > 0.0F)) {
    return absl::InvalidArgumentError("The overlay target has no size");
  }
  for (const OverlayVertex& vertex : frame.vertices) {
    if (!std::isfinite(vertex.x) || !std::isfinite(vertex.y)) {
      return absl::InvalidArgumentError(
          "An overlay vertex has no finite position");
    }
  }
  if (absl::Status status = ValidateBatches(frame, target); !status.ok()) {
    return status;
  }
  return ValidateAtlasUpdates(frame);
}

}
