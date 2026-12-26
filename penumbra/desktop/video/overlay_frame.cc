#include "penumbra/desktop/video/overlay_frame.h"

#include <cmath>
#include <cstddef>
#include <cstdint>

#include "absl/status/status.h"
#include "penumbra/desktop/video/video_geometry.h"
#include "penumbra/interface/port_types.h"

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

absl::Status ValidateImageUpdates(const OverlayFrame& frame) {
  for (const OverlayImageUpdate& update : frame.image_updates) {
    if (update.id == kNoOverlayImage) {
      return absl::InvalidArgumentError("An overlay image has no identifier");
    }
    if (update.size.width <= 0 || update.size.height <= 0 ||
        update.size.width > kMaxOverlayImageDimension ||
        update.size.height > kMaxOverlayImageDimension) {
      return absl::InvalidArgumentError("An overlay image has no valid size");
    }
    const size_t expected = static_cast<size_t>(update.size.width) *
                            static_cast<size_t>(update.size.height) *
                            kOverlayImageBytesPerPixel;
    if (update.rgba.size() != expected) {
      return absl::InvalidArgumentError(
          "An overlay image has the wrong number of bytes");
    }
  }
  for (const uint64_t released : frame.released_images) {
    if (released == kNoOverlayImage) {
      return absl::InvalidArgumentError("An overlay release names no image");
    }
  }
  return absl::OkStatus();
}

bool Unit(float value) { return value >= 0.0F && value <= 1.0F; }

bool WholeTriangles(const OverlayVertexRange& range, size_t vertices) {
  return range.vertex_count % kOverlayVerticesPerTriangle == 0 &&
         static_cast<uint64_t>(range.first_vertex) + range.vertex_count <=
             vertices;
}

absl::Status ValidateGlass(const OverlayFrame& frame,
                           const OverlayTargetInfo& target) {
  if (frame.glass.size() > kMaxOverlayGlass) {
    return absl::InvalidArgumentError("An overlay has too many glass surfaces");
  }
  for (const OverlayGlass& glass : frame.glass) {
    if (!Inside(glass.box, target.pixels) || glass.box.width == 0 ||
        glass.box.height == 0 || !Inside(glass.scissor, target.pixels)) {
      return absl::InvalidArgumentError("A glass surface leaves the target");
    }
    if (glass.backdrop.Empty() ||
        !WholeTriangles(glass.backdrop, frame.vertices.size()) ||
        !WholeTriangles(glass.tint, frame.vertices.size()) ||
        !WholeTriangles(glass.fallback, frame.vertices.size())) {
      return absl::InvalidArgumentError(
          "A glass surface must draw whole triangles of the overlay");
    }
    if (glass.filter.operation_count > kMaxVideoFilterOperations ||
        !std::isfinite(glass.filter.blur_percent) ||
        glass.filter.blur_percent < 0.0F) {
      return absl::InvalidArgumentError("A glass surface has no valid filter");
    }
    if (!Unit(glass.opacity)) {
      return absl::InvalidArgumentError("A glass surface has no valid opacity");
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
  if (absl::Status status = ValidateGlass(frame, target); !status.ok()) {
    return status;
  }
  if (absl::Status status = ValidateAtlasUpdates(frame); !status.ok()) {
    return status;
  }
  return ValidateImageUpdates(frame);
}

}
