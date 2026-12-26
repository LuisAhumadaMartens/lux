#ifndef TEST_PENUMBRA_DESKTOP_OVERLAY_QUADS_H_
#define TEST_PENUMBRA_DESKTOP_OVERLAY_QUADS_H_

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <span>
#include <vector>

#include "absl/status/statusor.h"
#include "penumbra/desktop/video/overlay_frame.h"
#include "penumbra/desktop/video/video_geometry.h"
#include "penumbra/interface/port_types.h"

namespace penumbra::desktop::testing {

struct GlassSurface {
  PixelRect box;
  VideoFilterStack filter = {};
  std::array<float, 4> tint = {};
  std::array<float, 4> fallback = {};
  float opacity = 1.0F;
  float turned_degrees = 0.0F;
};

class GlassLayers {
 public:
  void Set(std::span<const GlassSurface> surfaces, PixelSize target) {
    vertices_.clear();
    glass_.clear();
    for (const GlassSurface& surface : surfaces) {
      const Corners corners = CornersOf(surface);
      OverlayGlass glass;
      glass.box = surface.turned_degrees == 0.0F ? surface.box
                                                 : BoundsOf(corners, target);
      glass.scissor = PixelRect{
          .x = 0, .y = 0, .width = target.width, .height = target.height};
      glass.filter = surface.filter;
      glass.opacity = surface.opacity;
      glass.backdrop = Backdrop(corners, glass.box);
      glass.tint = Solid(surface, corners, surface.tint);
      glass.fallback = Solid(surface, corners, surface.fallback);
      glass_.push_back(glass);
    }
  }

  [[nodiscard]] std::span<const OverlayVertex> Vertices() const {
    return vertices_;
  }
  [[nodiscard]] std::span<const OverlayGlass> Glass() const { return glass_; }

 private:
  static constexpr float kBoxKind = 0.0F;
  static constexpr float kImageKind = 3.0F;
  static constexpr size_t kQuadVertices = 6;

  struct Corner {
    float x = 0;
    float y = 0;
    float local_x = 0;
    float local_y = 0;
  };
  using Corners = std::array<Corner, kQuadVertices>;

  static Corners CornersOf(const GlassSurface& surface) {
    constexpr float kHalfTurn = 180.0F;
    const float turn =
        surface.turned_degrees * std::numbers::pi_v<float> / kHalfTurn;
    const float half_width = static_cast<float>(surface.box.width) / 2.0F;
    const float half_height = static_cast<float>(surface.box.height) / 2.0F;
    const float centre_x = static_cast<float>(surface.box.x) + half_width;
    const float centre_y = static_cast<float>(surface.box.y) + half_height;
    constexpr std::array<std::array<float, 2>, kQuadVertices> kSigns = {
        {{-1.0F, -1.0F},
         {1.0F, -1.0F},
         {-1.0F, 1.0F},
         {1.0F, -1.0F},
         {1.0F, 1.0F},
         {-1.0F, 1.0F}}};
    Corners corners;
    for (size_t index = 0; index < corners.size(); ++index) {
      Corner& corner = corners.at(index);
      corner.local_x = kSigns.at(index).at(0) * half_width;
      corner.local_y = kSigns.at(index).at(1) * half_height;
      corner.x = centre_x + (corner.local_x * std::cos(turn)) -
                 (corner.local_y * std::sin(turn));
      corner.y = centre_y + (corner.local_x * std::sin(turn)) +
                 (corner.local_y * std::cos(turn));
    }
    return corners;
  }

  static PixelRect BoundsOf(const Corners& corners, PixelSize target) {
    float left = corners.front().x;
    float top = corners.front().y;
    float right = left;
    float bottom = top;
    for (const Corner& corner : corners) {
      left = std::min(left, corner.x);
      top = std::min(top, corner.y);
      right = std::max(right, corner.x);
      bottom = std::max(bottom, corner.y);
    }
    const auto x0 = std::max(static_cast<int32_t>(std::lround(left)), 0);
    const auto y0 = std::max(static_cast<int32_t>(std::lround(top)), 0);
    const auto x1 =
        std::min(static_cast<int32_t>(std::lround(right)), target.width);
    const auto y1 =
        std::min(static_cast<int32_t>(std::lround(bottom)), target.height);
    return PixelRect{.x = x0, .y = y0, .width = x1 - x0, .height = y1 - y0};
  }

  OverlayVertexRange Backdrop(const Corners& corners, const PixelRect& box) {
    const auto first = static_cast<uint32_t>(vertices_.size());
    for (const Corner& corner : corners) {
      OverlayVertex vertex;
      vertex.x = corner.x;
      vertex.y = corner.y;
      vertex.u = (corner.x - static_cast<float>(box.x)) /
                 static_cast<float>(box.width);
      vertex.v = (corner.y - static_cast<float>(box.y)) /
                 static_cast<float>(box.height);
      vertex.red = 1.0F;
      vertex.green = 1.0F;
      vertex.blue = 1.0F;
      vertex.alpha = 1.0F;
      vertex.kind = kImageKind;
      vertices_.push_back(vertex);
    }
    return {.first_vertex = first, .vertex_count = kQuadVertices};
  }

  OverlayVertexRange Solid(const GlassSurface& surface, const Corners& corners,
                           const std::array<float, 4>& colour) {
    const auto first = static_cast<uint32_t>(vertices_.size());
    if (colour.at(3) * surface.opacity <= 0.0F) {
      return {.first_vertex = first, .vertex_count = 0};
    }
    for (const Corner& corner : corners) {
      OverlayVertex vertex;
      vertex.x = corner.x;
      vertex.y = corner.y;
      vertex.red = colour.at(0);
      vertex.green = colour.at(1);
      vertex.blue = colour.at(2);
      vertex.alpha = colour.at(3) * surface.opacity;
      vertex.half_width = static_cast<float>(surface.box.width) / 2.0F;
      vertex.half_height = static_cast<float>(surface.box.height) / 2.0F;
      vertex.local_x = corner.local_x;
      vertex.local_y = corner.local_y;
      vertex.kind = kBoxKind;
      vertices_.push_back(vertex);
    }
    return {.first_vertex = first, .vertex_count = kQuadVertices};
  }

  std::vector<OverlayVertex> vertices_;
  std::vector<OverlayGlass> glass_;
};

class GlassOverlay final : public OverlaySource {
 public:
  GlassOverlay()
      : coverage_(static_cast<size_t>(kAtlasSide) * kAtlasSide, kCoverage) {
    for (const OverlayAtlas atlas :
         {OverlayAtlas::kGlyphs, OverlayAtlas::kIcons}) {
      atlases_.push_back(OverlayAtlasUpdate{
          .atlas = atlas,
          .atlas_size = PixelSize{.width = kAtlasSide, .height = kAtlasSide},
          .region =
              PixelRect{
                  .x = 0, .y = 0, .width = kAtlasSide, .height = kAtlasSide},
          .coverage = coverage_});
    }
  }

  absl::StatusOr<OverlayFrame> BuildOverlay(
      const OverlayTargetInfo& target) override {
    layers_.Set(surfaces, target.pixels);
    batches_.clear();
    if (!paints_the_fallback_itself) {
      return OverlayFrame{.vertices = layers_.Vertices(),
                          .batches = {},
                          .atlas_updates = {},
                          .image_updates = {},
                          .released_images = {},
                          .glass = layers_.Glass()};
    }
    for (const OverlayGlass& glass : layers_.Glass()) {
      if (!glass.fallback.Empty()) {
        batches_.push_back(
            OverlayBatch{.scissor = glass.scissor,
                         .first_vertex = glass.fallback.first_vertex,
                         .vertex_count = glass.fallback.vertex_count,
                         .image = kNoOverlayImage});
      }
    }
    return OverlayFrame{.vertices = layers_.Vertices(),
                        .batches = batches_,
                        .atlas_updates = atlases_,
                        .image_updates = {},
                        .released_images = {},
                        .glass = {}};
  }

  std::vector<GlassSurface> surfaces;
  bool paints_the_fallback_itself = false;

 private:
  static constexpr int32_t kAtlasSide = 4;
  static constexpr uint8_t kCoverage = 255;

  GlassLayers layers_;
  std::vector<OverlayBatch> batches_;
  std::vector<uint8_t> coverage_;
  std::vector<OverlayAtlasUpdate> atlases_;
};

class OverlayQuads final : public OverlaySource {
 public:
  static constexpr uint8_t kPartialCoverage = 128;

  explicit OverlayQuads(float alpha = 1.0F, bool glyph = false,
                        const std::array<double, 3>& first = {1.0, 1.0, 1.0}) {
    AddQuad(0.0F, first, alpha, false);
    AddQuad(64.0F, {0.5, 0.5, 0.5}, alpha, glyph);
    batches_.push_back(OverlayBatch{
        .scissor = PixelRect{.x = 0, .y = 0, .width = 128, .height = 32},
        .first_vertex = 0,
        .vertex_count = static_cast<uint32_t>(vertices_.size()),
        .image = kNoOverlayImage});
    coverage_.assign(static_cast<size_t>(kAtlasSide) * kAtlasSide,
                     kPartialCoverage);
    for (const OverlayAtlas atlas :
         {OverlayAtlas::kGlyphs, OverlayAtlas::kIcons}) {
      updates_.push_back(OverlayAtlasUpdate{
          .atlas = atlas,
          .atlas_size = PixelSize{.width = kAtlasSide, .height = kAtlasSide},
          .region =
              PixelRect{
                  .x = 0, .y = 0, .width = kAtlasSide, .height = kAtlasSide},
          .coverage = coverage_});
    }
  }

  OverlayTargetInfo last_target;

  absl::StatusOr<OverlayFrame> BuildOverlay(
      const OverlayTargetInfo& target) override {
    last_target = target;
    return OverlayFrame{.vertices = vertices_,
                        .batches = batches_,
                        .atlas_updates = updates_,
                        .image_updates = {},
                        .released_images = {},
                        .glass = {}};
  }

 private:
  static constexpr int32_t kAtlasSide = 4;
  static constexpr float kBoxWidth = 64.0F;
  static constexpr float kBoxHeight = 32.0F;

  void AddQuad(float left, const std::array<double, 3>& colour, float alpha,
               bool glyph) {
    const std::array<std::array<float, 2>, 6> corners = {{{0.0F, 0.0F},
                                                          {1.0F, 0.0F},
                                                          {0.0F, 1.0F},
                                                          {1.0F, 0.0F},
                                                          {1.0F, 1.0F},
                                                          {0.0F, 1.0F}}};
    for (const std::array<float, 2>& corner : corners) {
      OverlayVertex vertex;
      vertex.x = left + (corner.at(0) * kBoxWidth);
      vertex.y = corner.at(1) * kBoxHeight;
      vertex.red = static_cast<float>(colour.at(0));
      vertex.green = static_cast<float>(colour.at(1));
      vertex.blue = static_cast<float>(colour.at(2));
      vertex.alpha = alpha;
      vertex.kind = glyph ? 1.0F : 0.0F;
      vertex.half_width = kBoxWidth / 2.0F;
      vertex.half_height = kBoxHeight / 2.0F;
      vertex.local_x = (corner.at(0) - 0.5F) * kBoxWidth;
      vertex.local_y = (corner.at(1) - 0.5F) * kBoxHeight;
      vertices_.push_back(vertex);
    }
  }

  std::vector<OverlayVertex> vertices_;
  std::vector<OverlayBatch> batches_;
  std::vector<uint8_t> coverage_;
  std::vector<OverlayAtlasUpdate> updates_;
};

}

#endif
