#ifndef PENUMBRA_DESKTOP_VIDEO_OVERLAY_FRAME_H_
#define PENUMBRA_DESKTOP_VIDEO_OVERLAY_FRAME_H_

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "penumbra/desktop/video/video_geometry.h"
#include "penumbra/interface/port_types.h"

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

inline constexpr uint64_t kNoOverlayImage = 0;
inline constexpr int kMaxOverlayImageDimension = 8192;
inline constexpr size_t kOverlayImageBytesPerPixel = 4;

struct OverlayBatch {
  PixelRect scissor;
  uint32_t first_vertex = 0;
  uint32_t vertex_count = 0;
  uint64_t image = kNoOverlayImage;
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

struct OverlayImageUpdate {
  uint64_t id = kNoOverlayImage;
  PixelSize size;
  std::span<const uint8_t> rgba;
};

inline constexpr size_t kMaxOverlayGlass = 8;

struct OverlayVertexRange {
  uint32_t first_vertex = 0;
  uint32_t vertex_count = 0;

  [[nodiscard]] bool Empty() const { return vertex_count == 0; }
};

struct OverlayGlass {
  PixelRect box;
  PixelRect scissor;
  VideoFilterStack filter = {};
  OverlayVertexRange backdrop;
  OverlayVertexRange tint;
  OverlayVertexRange fallback;
  float opacity = 1.0F;
};

struct OverlayFrame {
  std::span<const OverlayVertex> vertices;
  std::span<const OverlayBatch> batches;
  std::span<const OverlayAtlasUpdate> atlas_updates;
  std::span<const OverlayImageUpdate> image_updates;
  std::span<const uint64_t> released_images;
  std::span<const OverlayGlass> glass;
};

enum class OverlayGamut : uint8_t {
  kSrgb,
  kDisplayP3,
  kRec2020,
};

[[nodiscard]] constexpr OverlayGamut NarrowerOverlayGamut(OverlayGamut first,
                                                          OverlayGamut second) {
  return first < second ? first : second;
}

[[nodiscard]] constexpr std::string_view OverlayGamutName(OverlayGamut gamut) {
  switch (gamut) {
    case OverlayGamut::kSrgb:
      return "srgb";
    case OverlayGamut::kDisplayP3:
      return "display-p3";
    case OverlayGamut::kRec2020:
      return "rec2020";
  }
  return "unknown";
}

struct OverlayTargetInfo {
  PixelSize pixels;
  float pixel_density = 1.0F;
  OverlayGamut gamut = OverlayGamut::kSrgb;
};

class OverlaySource {
 public:
  virtual ~OverlaySource() = default;
  virtual absl::StatusOr<OverlayFrame> BuildOverlay(
      const OverlayTargetInfo& target) = 0;
  virtual void DiscardOverlay() {}
};

inline constexpr uint32_t kOverlayVerticesPerTriangle = 3;

[[nodiscard]] absl::Status ValidateOverlayFrame(
    const OverlayFrame& frame, const OverlayTargetInfo& target);

}

#endif
