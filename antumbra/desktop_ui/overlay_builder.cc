#include "lux/desktop_ui/overlay_builder.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "lux/desktop_ui/caption_fonts.h"
#include "lux/desktop_ui/draw_list.h"
#include "lux/desktop_ui/font_face.h"
#include "lux/desktop_ui/geometry.h"
#include "lux/desktop_ui/glyph_atlas.h"
#include "lux/desktop_ui/icons.h"
#include "penumbra/desktop/video/overlay_frame.h"
#include "penumbra/desktop/video/video_geometry.h"
#include "umbra/observability/log.h"

namespace lux::desktop_ui {
namespace {

using penumbra::desktop::OverlayAtlas;
using penumbra::desktop::OverlayAtlasUpdate;
using penumbra::desktop::OverlayBatch;
using penumbra::desktop::OverlayFrame;
using penumbra::desktop::OverlayTargetInfo;
using penumbra::desktop::OverlayVertex;
using penumbra::desktop::PixelRect;
using penumbra::desktop::PixelSize;

constexpr std::size_t kVerticesPerQuad = 6;
constexpr float kFringe = 1.0F;
constexpr float kKindBox = 0.0F;
constexpr float kKindGlyph = 1.0F;
constexpr float kKindIcon = 2.0F;

PixelRect DeviceClip(const Rect& rect, float density) {
  const int left = static_cast<int>(std::floor(rect.x * density));
  const int top = static_cast<int>(std::floor(rect.y * density));
  const int right = static_cast<int>(std::ceil(rect.Right() * density));
  const int bottom = static_cast<int>(std::ceil(rect.Bottom() * density));
  return PixelRect{.x = left,
                   .y = top,
                   .width = std::max(0, right - left),
                   .height = std::max(0, bottom - top)};
}

PixelRect Intersect(const PixelRect& first, const PixelRect& second) {
  const int left = std::max(first.x, second.x);
  const int top = std::max(first.y, second.y);
  const int right = std::min(first.x + first.width, second.x + second.width);
  const int bottom = std::min(first.y + first.height, second.y + second.height);
  return PixelRect{.x = left,
                   .y = top,
                   .width = std::max(0, right - left),
                   .height = std::max(0, bottom - top)};
}

}

absl::StatusOr<std::shared_ptr<UiOverlayBuilder>> UiOverlayBuilder::Create(
    std::shared_ptr<const FontFace> font, int glyph_atlas_size) {
  if (font == nullptr || glyph_atlas_size <= 0) {
    return absl::InvalidArgumentError(
        "A font and a positive glyph atlas size are required");
  }
  return std::shared_ptr<UiOverlayBuilder>(
      new UiOverlayBuilder(std::move(font), glyph_atlas_size));
}

UiOverlayBuilder::UiOverlayBuilder(std::shared_ptr<const FontFace> font,
                                   int glyph_atlas_size)
    : font_(std::move(font)), atlas_(glyph_atlas_size) {}

void UiOverlayBuilder::AppendQuad(const Quad& quad,
                                  const OverlayVertex& prototype) {
  struct Corner {
    float x;
    float y;
    float u;
    float v;
  };
  const std::array<Corner, 4> corners = {{
      {.x = quad.left, .y = quad.top, .u = quad.u0, .v = quad.v0},
      {.x = quad.right, .y = quad.top, .u = quad.u1, .v = quad.v0},
      {.x = quad.left, .y = quad.bottom, .u = quad.u0, .v = quad.v1},
      {.x = quad.right, .y = quad.bottom, .u = quad.u1, .v = quad.v1},
  }};
  constexpr std::array<std::size_t, kVerticesPerQuad> kOrder = {0, 1, 2,
                                                                1, 3, 2};
  for (const std::size_t index : kOrder) {
    const Corner& corner = corners.at(index);
    OverlayVertex vertex = prototype;
    vertex.x = corner.x;
    vertex.y = corner.y;
    vertex.u = corner.u;
    vertex.v = corner.v;
    vertex.local_x = corner.x - quad.centre_x;
    vertex.local_y = corner.y - quad.centre_y;
    vertices_.push_back(vertex);
  }
}

void UiOverlayBuilder::CloseBatch(const PixelRect& scissor) {
  const auto end = static_cast<std::uint32_t>(vertices_.size());
  if (end <= batch_start_) {
    return;
  }
  if (scissor.width <= 0 || scissor.height <= 0) {
    vertices_.resize(batch_start_);
    return;
  }
  OverlayBatch batch;
  batch.scissor = scissor;
  batch.first_vertex = batch_start_;
  batch.vertex_count = end - batch_start_;
  batches_.push_back(batch);
  batch_start_ = end;
}

void UiOverlayBuilder::AppendBox(const RoundedRectCommand& box, float density) {
  const float width = box.rect.width * density;
  const float height = box.rect.height * density;
  if (width <= 0 || height <= 0) {
    return;
  }
  OverlayVertex prototype;
  prototype.red = box.fill.red;
  prototype.green = box.fill.green;
  prototype.blue = box.fill.blue;
  prototype.alpha = box.fill.alpha;
  prototype.half_width = width / 2;
  prototype.half_height = height / 2;
  prototype.radius =
      std::min(box.radius * density, std::min(width, height) / 2);
  prototype.border_width = box.border_width * density;
  prototype.border_red = box.border.red;
  prototype.border_green = box.border.green;
  prototype.border_blue = box.border.blue;
  prototype.border_alpha = box.border.alpha;
  prototype.kind = kKindBox;
  Quad quad;
  quad.centre_x = (box.rect.x * density) + (width / 2);
  quad.centre_y = (box.rect.y * density) + (height / 2);
  quad.left = (box.rect.x * density) - kFringe;
  quad.top = (box.rect.y * density) - kFringe;
  quad.right = (box.rect.x * density) + width + kFringe;
  quad.bottom = (box.rect.y * density) + height + kFringe;
  AppendQuad(quad, prototype);
}

void UiOverlayBuilder::AppendIcon(const IconCommand& icon, float density) {
  const float width = icon.rect.width * density;
  const float height = icon.rect.height * density;
  if (width <= 0 || height <= 0) {
    return;
  }
  const float scale = IconSdfAtlas::CellScale();
  const Point centre = icon.rect.Centre();
  const IconAtlasCell cell = IconSdfAtlas::Cell(icon.icon);
  OverlayVertex prototype;
  prototype.red = icon.color.red;
  prototype.green = icon.color.green;
  prototype.blue = icon.color.blue;
  prototype.alpha = icon.color.alpha;
  prototype.kind = kKindIcon;
  Quad quad;
  quad.left = (centre.x * density) - (width * scale / 2);
  quad.right = (centre.x * density) + (width * scale / 2);
  quad.top = (centre.y * density) - (height * scale / 2);
  quad.bottom = (centre.y * density) + (height * scale / 2);
  quad.u0 = cell.u0;
  quad.v0 = cell.v0;
  quad.u1 = cell.u1;
  quad.v1 = cell.v1;
  AppendQuad(quad, prototype);
}

void UiOverlayBuilder::SetDrawList(DrawList list,
                                   std::shared_ptr<const CaptionFonts> fonts) {
  draw_list_ = std::move(list);
  if (caption_fonts_ != fonts) {
    atlas_.Reset();
    caption_fonts_ = std::move(fonts);
  }
}

bool UiOverlayBuilder::AppendGlyph(const GlyphCommand& glyph, float density,
                                   bool allow_failure) {
  const auto* face = glyph.face_id == 0 || caption_fonts_ == nullptr
                         ? nullptr
                         : caption_fonts_->Find(glyph.face_id);
  if (glyph.face_id != 0 && face == nullptr) {
    return true;
  }
  const float pixel_size = glyph.font_size * density;
  auto found = atlas_.Lookup(face == nullptr ? *font_ : *face->rasteriser,
                             glyph.glyph, pixel_size, glyph.face_id);
  if (!found.ok() && face != nullptr &&
      absl::IsInvalidArgument(found.status())) {
    if (!face->reported_invalid_outline) {
      face->reported_invalid_outline = true;
      LUX_LOG(kText, kWarning) << "ASS caption glyph could not be drawn; using "
                                  "the bundled missing glyph";
    }
    found = atlas_.Lookup(*font_, 0, pixel_size);
  }
  if (!found.ok()) {
    return allow_failure || !absl::IsResourceExhausted(found.status());
  }
  if (found->width <= 0 || found->height <= 0) {
    return true;
  }
  const float origin_x = std::round(glyph.origin.x * density);
  const float origin_y = std::round(glyph.origin.y * density);
  OverlayVertex prototype;
  prototype.red = glyph.color.red;
  prototype.green = glyph.color.green;
  prototype.blue = glyph.color.blue;
  prototype.alpha = glyph.color.alpha;
  prototype.kind = kKindGlyph;
  Quad quad;
  quad.left = origin_x + static_cast<float>(found->left);
  quad.top = origin_y - static_cast<float>(found->top);
  quad.right = quad.left + static_cast<float>(found->width);
  quad.bottom = quad.top + static_cast<float>(found->height);
  quad.u0 = found->u0;
  quad.v0 = found->v0;
  quad.u1 = found->u1;
  quad.v1 = found->v1;
  AppendQuad(quad, prototype);
  return true;
}

bool UiOverlayBuilder::Build(const OverlayTargetInfo& target,
                             bool allow_failure) {
  vertices_.clear();
  batches_.clear();
  batch_start_ = 0;
  const float density = target.pixel_density;
  const PixelRect full{.x = 0,
                       .y = 0,
                       .width = target.pixels.width,
                       .height = target.pixels.height};
  std::vector<PixelRect> clips;
  const auto current = [&]() -> PixelRect {
    return clips.empty() ? full : clips.back();
  };
  for (const DrawCommand& command : draw_list_.Commands()) {
    if (const auto* box = std::get_if<RoundedRectCommand>(&command)) {
      AppendBox(*box, density);
    } else if (const auto* icon = std::get_if<IconCommand>(&command)) {
      AppendIcon(*icon, density);
    } else if (const auto* glyph = std::get_if<GlyphCommand>(&command)) {
      if (!AppendGlyph(*glyph, density, allow_failure)) {
        return false;
      }
    } else if (const auto* push = std::get_if<PushClipCommand>(&command)) {
      CloseBatch(current());
      clips.push_back(Intersect(current(), DeviceClip(push->rect, density)));
    } else if (std::holds_alternative<PopClipCommand>(command)) {
      CloseBatch(current());
      if (!clips.empty()) {
        clips.pop_back();
      }
    }
  }
  CloseBatch(current());
  return true;
}

void UiOverlayBuilder::CollectAtlasUpdates() {
  updates_.clear();
  if (!icons_sent_) {
    const int size = IconSdfAtlas::Size();
    OverlayAtlasUpdate update;
    update.atlas = OverlayAtlas::kIcons;
    update.atlas_size = PixelSize{.width = size, .height = size};
    update.region = PixelRect{.x = 0, .y = 0, .width = size, .height = size};
    update.coverage = icons_.Pixels();
    updates_.push_back(update);
    icons_sent_ = true;
  }
  const int size = atlas_.Size();
  const PixelRect whole{.x = 0, .y = 0, .width = size, .height = size};
  PixelRect region = whole;
  if (glyphs_sent_) {
    const std::optional<AtlasRegion>& dirty = atlas_.DirtyRegion();
    if (!dirty.has_value()) {
      return;
    }
    region = PixelRect{.x = dirty->x,
                       .y = dirty->y,
                       .width = dirty->width,
                       .height = dirty->height};
  }
  OverlayAtlasUpdate update;
  update.atlas = OverlayAtlas::kGlyphs;
  update.atlas_size = PixelSize{.width = size, .height = size};
  update.region = region;
  const std::span<const std::uint8_t> pixels(atlas_.Pixels());
  if (region == whole) {
    update.coverage = pixels;
  } else {
    glyph_region_.clear();
    glyph_region_.reserve(static_cast<std::size_t>(region.width) *
                          static_cast<std::size_t>(region.height));
    for (int row = 0; row < region.height; ++row) {
      const std::size_t offset = (static_cast<std::size_t>(region.y + row) *
                                  static_cast<std::size_t>(size)) +
                                 static_cast<std::size_t>(region.x);
      const std::span<const std::uint8_t> line =
          pixels.subspan(offset, static_cast<std::size_t>(region.width));
      glyph_region_.insert(glyph_region_.end(), line.begin(), line.end());
    }
    update.coverage = glyph_region_;
  }
  updates_.push_back(update);
  atlas_.ClearDirty();
  glyphs_sent_ = true;
}

absl::StatusOr<OverlayFrame> UiOverlayBuilder::BuildOverlay(
    const OverlayTargetInfo& target) {
  if (before_build_) {
    before_build_();
  }
  if (!Build(target, false)) {
    atlas_.Reset();
    Build(target, true);
  }
  CollectAtlasUpdates();
  return OverlayFrame{
      .vertices = vertices_, .batches = batches_, .atlas_updates = updates_};
}

}
