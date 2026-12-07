#ifndef PENUMBRA_DESKTOP_VIDEO_OVERLAY_FRAME_H_
#define PENUMBRA_DESKTOP_VIDEO_OVERLAY_FRAME_H_

#include <cstdint>
#include <span>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "penumbra/desktop/video/video_geometry.h"

namespace penumbra::desktop {

struct OverlayVertex {
  float x = 0;
  float y = 0;
  float u = 0;
  float v = 0;
  float red = 0;
  float green = 0;
  float blue = 0;
  float alpha = 0;
  float half_width = 0;
  float half_height = 0;
  float radius = 0;
  float border_width = 0;
  float border_red = 0;
  float border_green = 0;
  float border_blue = 0;
  float border_alpha = 0;
  float local_x = 0;
  float local_y = 0;
  float kind = 0;
};

struct OverlayBatch {
  PixelRect scissor;
  uint32_t first_vertex = 0;
  uint32_t vertex_count = 0;
};

enum class OverlayAtlas : uint8_t {
  kGlyphs,
  kIcons,
};

struct OverlayAtlasUpdate {
  OverlayAtlas atlas = OverlayAtlas::kGlyphs;
  PixelSize atlas_size;
  PixelRect region;
  std::span<const uint8_t> coverage;
};

struct OverlayFrame {
  std::span<const OverlayVertex> vertices;
  std::span<const OverlayBatch> batches;
  std::span<const OverlayAtlasUpdate> atlas_updates;
};

struct OverlayTargetInfo {
  PixelSize pixels;
  float pixel_density = 1.0F;
};

class OverlaySource {
 public:
  virtual ~OverlaySource() = default;
  virtual absl::StatusOr<OverlayFrame> BuildOverlay(
      const OverlayTargetInfo& target) = 0;
};

inline constexpr uint32_t kOverlayVerticesPerTriangle = 3;

[[nodiscard]] absl::Status ValidateOverlayFrame(
    const OverlayFrame& frame, const OverlayTargetInfo& target);

}

#endif
