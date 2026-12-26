#include "lux/desktop_ui/overlay_builder.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "lux/desktop_ui/caption_fonts.h"
#include "lux/desktop_ui/draw_list.h"
#include "lux/desktop_ui/font_face.h"
#include "lux/desktop_ui/generated/icon_ids.h"
#include "lux/desktop_ui/geometry.h"
#include "lux/desktop_ui/glyph_atlas.h"
#include "lux/desktop_ui/icons.h"
#include "lux/desktop_ui/structure.h"
#include "lux/desktop_ui/system_fallback.h"
#include "lux/desktop_ui/text_shaper.h"
#include "penumbra/desktop/video/overlay_frame.h"
#include "penumbra/desktop/video/video_geometry.h"
#include "penumbra/interface/port_types.h"
#include "umbra/observability/log.h"
#include "umbra/player/text_track.h"
#include "umbra/theme/svg_icon.h"

namespace lux::desktop_ui {
namespace {

using penumbra::desktop::OverlayAtlas;
using penumbra::desktop::OverlayAtlasUpdate;
using penumbra::desktop::OverlayBatch;
using penumbra::desktop::OverlayFrame;
using penumbra::desktop::OverlayImageUpdate;
using penumbra::desktop::OverlayTargetInfo;
using penumbra::desktop::OverlayVertex;
using penumbra::desktop::PixelRect;
using penumbra::desktop::PixelSize;

constexpr std::size_t kVerticesPerQuad = 6;
constexpr float kFringe = 1.0F;
constexpr float kKindBox = 0.0F;
constexpr float kKindGlyph = 1.0F;
constexpr float kKindIcon = 2.0F;
constexpr float kKindImage = 3.0F;
constexpr std::uint32_t kPremultiplyRound = 127;
constexpr std::uint32_t kMaxChannel = 255;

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

std::span<const std::uint8_t> RegionPixels(
    const std::vector<std::uint8_t>& atlas, int stride, const PixelRect& region,
    std::vector<std::uint8_t>& scratch) {
  const std::span<const std::uint8_t> pixels(atlas);
  if (region.x == 0 && region.y == 0 && region.width == stride &&
      static_cast<std::size_t>(region.height) *
              static_cast<std::size_t>(region.width) ==
          pixels.size()) {
    return pixels;
  }
  scratch.clear();
  scratch.reserve(static_cast<std::size_t>(region.width) *
                  static_cast<std::size_t>(region.height));
  for (int row = 0; row < region.height; ++row) {
    const std::size_t offset = (static_cast<std::size_t>(region.y + row) *
                                static_cast<std::size_t>(stride)) +
                               static_cast<std::size_t>(region.x);
    const std::span<const std::uint8_t> line =
        pixels.subspan(offset, static_cast<std::size_t>(region.width));
    scratch.insert(scratch.end(), line.begin(), line.end());
  }
  return scratch;
}

}

absl::StatusOr<std::shared_ptr<UiOverlayBuilder>> UiOverlayBuilder::Create(
    std::shared_ptr<const FontFace> font, int glyph_atlas_size) {
  if (font == nullptr || glyph_atlas_size <= 0) {
    return absl::InvalidArgumentError(
        "A font and a positive glyph atlas size are required");
  }
  absl::StatusOr<std::shared_ptr<const IconSet>> icons = DefaultIconSet();
  if (!icons.ok()) {
    return icons.status();
  }
  return std::shared_ptr<UiOverlayBuilder>(new UiOverlayBuilder(
      std::move(font), glyph_atlas_size, IconSet(**icons)));
}

UiOverlayBuilder::UiOverlayBuilder(std::shared_ptr<const FontFace> font,
                                   int glyph_atlas_size, IconSet icons)
    : font_(std::move(font)),
      atlas_(glyph_atlas_size),
      icon_set_(std::move(icons)) {}

absl::Status UiOverlayBuilder::EnsureIcons(float density) {
  const int scale = IconPixelsPerUnit(density);
  if (icons_.has_value() && icons_->PixelsPerUnit() == scale) {
    return absl::OkStatus();
  }
  absl::StatusOr<IconCoverageAtlas> atlas =
      IconCoverageAtlas::Create(icon_set_, scale, kAnimationCells);
  if (!atlas.ok()) {
    return atlas.status();
  }
  icons_.emplace(*std::move(atlas));
  icons_sent_ = false;
  return absl::OkStatus();
}

absl::Status UiOverlayBuilder::SetIcons(IconSet icons) {
  const int scale =
      icons_.has_value() ? icons_->PixelsPerUnit() : IconPixelsPerUnit(1.0F);
  absl::StatusOr<IconCoverageAtlas> atlas =
      IconCoverageAtlas::Create(icons, scale, kAnimationCells);
  if (!atlas.ok()) {
    return atlas.status();
  }
  icon_set_ = std::move(icons);
  icons_.emplace(*std::move(atlas));
  icons_sent_ = false;
  return absl::OkStatus();
}

absl::Status UiOverlayBuilder::RedrawIcon(IconId icon,
                                          const umbra::theme::SvgIcon& source) {
  if (!icons_.has_value()) {
    if (absl::Status status = EnsureIcons(1.0F); !status.ok()) {
      return status;
    }
  }
  if (!icons_.has_value()) {
    return absl::InternalError("icon atlas is unavailable");
  }
  if (absl::Status status = icons_->Redraw(icon, source); !status.ok()) {
    return status;
  }
  icon_set_.insert_or_assign(std::string(IconName(icon)), source);
  return absl::OkStatus();
}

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
    Point at{corner.x, corner.y};
    if (!motions_.empty()) {
      const Motion& motion = motions_.back();
      at = motion.transform.Apply(at);
      vertex.alpha *= motion.opacity;
      vertex.border_alpha *= motion.opacity;
    }
    vertex.x = at.x;
    vertex.y = at.y;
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
  batch.image = batch_image_;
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
  if (width <= 0 || height <= 0 || !icons_.has_value()) {
    return;
  }
  const float scale = icons_->CellScale();
  const Point centre = icon.rect.Centre();
  IconAtlasCell cell = icons_->Cell(icon.icon);
  if (icon.shape != nullptr) {
    if (icon.cells.needed > 0) {
      short_of_cells_ = icon.cells.needed > icons_->SpareCells() - spare_used_;
    }
    if (!short_of_cells_ &&
        icons_->RedrawSpare(spare_used_, *icon.shape).ok()) {
      cell = icons_->SpareCell(spare_used_);
      ++spare_used_;
    } else if (!icon.cells.stands_in) {
      return;
    }
  }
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

void UiOverlayBuilder::PushMotion(const PushMotionCommand& command,
                                  float density) {
  Affine transform = command.transform;
  transform.e *= density;
  transform.f *= density;
  float opacity = command.opacity;
  if (!motions_.empty()) {
    transform = motions_.back().transform.After(transform);
    opacity *= motions_.back().opacity;
  }
  motions_.push_back(Motion{.transform = transform, .opacity = opacity});
}

Rect UiOverlayBuilder::Moved(const Rect& rect, float density) const {
  if (motions_.empty()) {
    return rect;
  }
  const Affine& t = motions_.back().transform;
  const Affine linear{.a = t.a,
                      .b = t.b,
                      .c = t.c,
                      .d = t.d,
                      .e = t.e / density,
                      .f = t.f / density};
  const std::array<Point, 4> corners = {
      linear.Apply(Point{rect.x, rect.y}),
      linear.Apply(Point{rect.Right(), rect.y}),
      linear.Apply(Point{rect.x, rect.Bottom()}),
      linear.Apply(Point{rect.Right(), rect.Bottom()})};
  float left = corners[0].x;
  float top = corners[0].y;
  float right = left;
  float bottom = top;
  for (const Point& corner : corners) {
    left = std::min(left, corner.x);
    top = std::min(top, corner.y);
    right = std::max(right, corner.x);
    bottom = std::max(bottom, corner.y);
  }
  return Rect{left, top, right - left, bottom - top};
}

void UiOverlayBuilder::SelectImage(std::uint64_t key,
                                   const PixelRect& scissor) {
  if (key != batch_image_) {
    CloseBatch(scissor);
    batch_image_ = key;
  }
}

std::uint64_t UiOverlayBuilder::ImageKeyFor(
    const std::shared_ptr<const umbra::player::BitmapCue>& image) {
  if (image == nullptr || image->width == 0 || image->height == 0 ||
      image->width > static_cast<std::uint32_t>(
                         penumbra::desktop::kMaxOverlayImageDimension) ||
      image->height > static_cast<std::uint32_t>(
                          penumbra::desktop::kMaxOverlayImageDimension) ||
      image->rgba.size() != static_cast<std::size_t>(image->width) *
                                image->height *
                                penumbra::desktop::kOverlayImageBytesPerPixel) {
    return penumbra::desktop::kNoOverlayImage;
  }
  ResidentImage& resident = images_[image.get()];
  if (resident.cue == nullptr) {
    resident.cue = image;
    resident.key = next_image_key_++;
  }
  resident.used = true;
  return resident.key;
}

void UiOverlayBuilder::AppendImage(const ImageCommand& image, float density) {
  const float width = image.rect.width * density;
  const float height = image.rect.height * density;
  if (width <= 0 || height <= 0) {
    return;
  }
  OverlayVertex prototype;
  prototype.red = 1.0F;
  prototype.green = 1.0F;
  prototype.blue = 1.0F;
  prototype.alpha = std::clamp(image.opacity, 0.0F, 1.0F);
  prototype.kind = kKindImage;
  Quad quad;
  quad.left = image.rect.x * density;
  quad.top = image.rect.y * density;
  quad.right = quad.left + width;
  quad.bottom = quad.top + height;
  quad.centre_x = quad.left + (width / 2);
  quad.centre_y = quad.top + (height / 2);
  quad.u0 = 0.0F;
  quad.v0 = 0.0F;
  quad.u1 = 1.0F;
  quad.v1 = 1.0F;
  AppendQuad(quad, prototype);
}

penumbra::desktop::OverlayVertexRange UiOverlayBuilder::AppendGlassBackdrop(
    const Rect& rect, float density, const PixelRect& box) {
  const std::size_t first = vertices_.size();
  OverlayVertex prototype;
  prototype.red = 1.0F;
  prototype.green = 1.0F;
  prototype.blue = 1.0F;
  prototype.alpha = 1.0F;
  prototype.kind = kKindImage;
  Quad quad;
  quad.left = rect.x * density;
  quad.top = rect.y * density;
  quad.right = rect.Right() * density;
  quad.bottom = rect.Bottom() * density;
  quad.centre_x = (quad.left + quad.right) / 2;
  quad.centre_y = (quad.top + quad.bottom) / 2;
  AppendQuad(quad, prototype);
  for (std::size_t index = first; index < vertices_.size(); ++index) {
    OverlayVertex& vertex = vertices_[index];
    vertex.alpha = 1.0F;
    vertex.u =
        (vertex.x - static_cast<float>(box.x)) / static_cast<float>(box.width);
    vertex.v =
        (vertex.y - static_cast<float>(box.y)) / static_cast<float>(box.height);
  }
  return {.first_vertex = static_cast<std::uint32_t>(first),
          .vertex_count = static_cast<std::uint32_t>(vertices_.size() - first)};
}

penumbra::desktop::OverlayVertexRange UiOverlayBuilder::AppendGlassSolid(
    const Rect& rect, const Rgba& colour, float density) {
  const std::size_t first = vertices_.size();
  if (colour.alpha > 0.0F) {
    AppendBox(RoundedRectCommand{.rect = rect,
                                 .radius = 0.0F,
                                 .fill = colour,
                                 .border_width = 0.0F,
                                 .border = Rgba{}},
              density);
  }
  return {.first_vertex = static_cast<std::uint32_t>(first),
          .vertex_count = static_cast<std::uint32_t>(vertices_.size() - first)};
}

void UiOverlayBuilder::AppendGlass(const GlassCommand& glass,
                                   const OverlayTargetInfo& target,
                                   const PixelRect& scissor) {
  const float density = target.pixel_density;
  const auto pixel = [density](float value) {
    return static_cast<int>(std::lround(value * density));
  };
  const Rect bounds = Moved(glass.rect, density);
  const float motion = motions_.empty() ? 1.0F : motions_.back().opacity;
  const PixelRect box =
      Intersect(PixelRect{.x = pixel(bounds.x),
                          .y = pixel(bounds.y),
                          .width = pixel(bounds.Right()) - pixel(bounds.x),
                          .height = pixel(bounds.Bottom()) - pixel(bounds.y)},
                PixelRect{.x = 0,
                          .y = 0,
                          .width = target.pixels.width,
                          .height = target.pixels.height});
  const PixelRect visible = Intersect(box, scissor);
  if (visible.width <= 0 || visible.height <= 0 ||
      glass_.size() >= penumbra::desktop::kMaxOverlayGlass) {
    return;
  }
  penumbra::VideoFilterStack filter = glass.filter;
  if (glass.blur_radius.has_value()) {
    constexpr float kPercent = 100.0F;
    filter.blur_percent = std::max(0.0F, *glass.blur_radius) * density *
                          kPercent /
                          static_cast<float>(std::min(box.width, box.height));
  }
  CloseBatch(scissor);
  penumbra::desktop::OverlayGlass surface;
  surface.box = box;
  surface.scissor = scissor;
  surface.filter = filter;
  surface.backdrop = AppendGlassBackdrop(glass.rect, density, box);
  surface.tint =
      AppendGlassSolid(glass.rect, Scaled(glass.tint, glass.opacity), density);
  surface.fallback = AppendGlassSolid(
      glass.rect, Scaled(glass.fallback, glass.opacity), density);
  surface.opacity = std::clamp(glass.opacity * motion, 0.0F, 1.0F);
  batch_start_ = static_cast<std::uint32_t>(vertices_.size());
  glass_.push_back(surface);
}

void UiOverlayBuilder::ApplyUnbatched(const DrawCommand& command,
                                      const OverlayTargetInfo& target,
                                      const PixelRect& scissor) {
  if (const auto* glass = std::get_if<GlassCommand>(&command)) {
    AppendGlass(*glass, target, scissor);
  } else if (const auto* motion = std::get_if<PushMotionCommand>(&command)) {
    PushMotion(*motion, target.pixel_density);
  } else if (std::holds_alternative<PopMotionCommand>(command)) {
    if (!motions_.empty()) {
      motions_.pop_back();
    }
  }
}

void UiOverlayBuilder::CollectImageUpdates() {
  image_updates_.clear();
  image_pixels_.clear();
  if (!std::exchange(keep_releases_, false)) {
    released_images_.clear();
  }
  for (auto it = images_.begin(); it != images_.end();) {
    ResidentImage& resident = it->second;
    if (!resident.used) {
      if (resident.sent) {
        released_images_.push_back(resident.key);
      }
      it = images_.erase(it);
      continue;
    }
    if (!resident.sent) {
      const umbra::player::BitmapCue& cue = *resident.cue;
      std::vector<std::uint8_t>& pixels = image_pixels_.emplace_back(cue.rgba);
      for (std::size_t offset = 0; offset + 3 < pixels.size(); offset += 4) {
        const std::uint32_t alpha = pixels[offset + 3];
        for (std::size_t channel = 0; channel < 3; ++channel) {
          pixels[offset + channel] = static_cast<std::uint8_t>(
              ((pixels[offset + channel] * alpha) + kPremultiplyRound) /
              kMaxChannel);
        }
      }
      OverlayImageUpdate update;
      update.id = resident.key;
      update.size = PixelSize{.width = static_cast<int>(cue.width),
                              .height = static_cast<int>(cue.height)};
      update.rgba = pixels;
      image_updates_.push_back(update);
      resident.sent = true;
    }
    ++it;
  }
}

void UiOverlayBuilder::SetInterfaceFaces(
    std::shared_ptr<const FontFace> primary,
    std::shared_ptr<const FontFace> system,
    std::shared_ptr<const SystemFallback> fallback) {
  if (primary == nullptr) {
    return;
  }
  font_ = std::move(primary);
  system_font_ = std::move(system);
  system_fallback_ = std::move(fallback);
  atlas_.Reset();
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
  const bool system = glyph.face_id == kSystemFaceId;
  const bool fallback = !system && glyph.face_id >= kFirstFallbackFaceId;
  const auto* attached =
      glyph.face_id == 0 || system || fallback || caption_fonts_ == nullptr
          ? nullptr
          : caption_fonts_->Find(glyph.face_id);
  const FontFace* face = nullptr;
  if (attached != nullptr) {
    face = attached->rasteriser.get();
  } else if (fallback && system_fallback_ != nullptr) {
    face = system_fallback_->Find(glyph.face_id);
  }
  if (glyph.face_id != 0 && face == nullptr &&
      !(system && system_font_ != nullptr)) {
    return true;
  }
  const FontFace& plain = system ? *system_font_ : *font_;
  const float pixel_size = glyph.font_size * density;
  auto found = atlas_.Lookup(face == nullptr ? plain : *face, glyph.glyph,
                             pixel_size, glyph.face_id, glyph.style);
  if (!found.ok() && attached != nullptr &&
      absl::IsInvalidArgument(found.status())) {
    if (!attached->reported_invalid_outline) {
      attached->reported_invalid_outline = true;
      LUX_LOG(kText, kWarning) << "ASS caption glyph could not be drawn; using "
                                  "the bundled missing glyph";
    }
    found = atlas_.Lookup(*font_, 0, pixel_size, 0, glyph.style);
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
  glass_.clear();
  batch_start_ = 0;
  batch_image_ = 0;
  for (auto& [pointer, resident] : images_) {
    resident.used = false;
  }
  const float density = target.pixel_density;
  const PixelRect full{.x = 0,
                       .y = 0,
                       .width = target.pixels.width,
                       .height = target.pixels.height};
  std::vector<PixelRect> clips;
  motions_.clear();
  spare_used_ = 0;
  short_of_cells_ = false;
  const auto current = [&]() -> PixelRect {
    return clips.empty() ? full : clips.back();
  };
  for (const DrawCommand& command : draw_list_.Commands()) {
    if (const auto* box = std::get_if<RoundedRectCommand>(&command)) {
      SelectImage(0, current());
      AppendBox(*box, density);
    } else if (const auto* icon = std::get_if<IconCommand>(&command)) {
      SelectImage(0, current());
      AppendIcon(*icon, density);
    } else if (const auto* image = std::get_if<ImageCommand>(&command)) {
      const std::uint64_t key = ImageKeyFor(image->image);
      if (key != penumbra::desktop::kNoOverlayImage) {
        SelectImage(key, current());
        AppendImage(*image, density);
      }
    } else if (const auto* glyph = std::get_if<GlyphCommand>(&command)) {
      SelectImage(0, current());
      if (!AppendGlyph(*glyph, density, allow_failure)) {
        return false;
      }
    } else if (const auto* push = std::get_if<PushClipCommand>(&command)) {
      CloseBatch(current());
      clips.push_back(Intersect(
          current(), DeviceClip(Moved(push->rect, density), density)));
    } else if (std::holds_alternative<PopClipCommand>(command)) {
      CloseBatch(current());
      if (!clips.empty()) {
        clips.pop_back();
      }
    } else {
      ApplyUnbatched(command, target, current());
    }
  }
  CloseBatch(current());
  return true;
}

void UiOverlayBuilder::CollectAtlasUpdates() {
  updates_.clear();
  if (icons_.has_value()) {
    const PixelSize atlas_size{.width = icons_->Width(),
                               .height = icons_->Height()};
    const PixelRect whole{
        .x = 0, .y = 0, .width = atlas_size.width, .height = atlas_size.height};
    std::optional<PixelRect> region;
    if (!icons_sent_) {
      region = whole;
    } else if (icons_->DirtyRegion().has_value()) {
      const IconAtlasRegion& dirty = *icons_->DirtyRegion();
      region = PixelRect{.x = dirty.x,
                         .y = dirty.y,
                         .width = dirty.width,
                         .height = dirty.height};
    }
    if (region.has_value()) {
      OverlayAtlasUpdate update;
      update.atlas = OverlayAtlas::kIcons;
      update.atlas_size = atlas_size;
      update.region = *region;
      update.coverage = RegionPixels(icons_->Pixels(), atlas_size.width,
                                     *region, icon_region_);
      updates_.push_back(update);
      icons_->ClearDirty();
      icons_sent_ = true;
    }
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
  update.coverage = RegionPixels(atlas_.Pixels(), size, region, glyph_region_);
  updates_.push_back(update);
  atlas_.ClearDirty();
  glyphs_sent_ = true;
}

void UiOverlayBuilder::DiscardOverlay() {
  for (const OverlayAtlasUpdate& update : updates_) {
    bool& sent =
        update.atlas == OverlayAtlas::kIcons ? icons_sent_ : glyphs_sent_;
    sent = false;
  }
  for (const OverlayImageUpdate& update : image_updates_) {
    for (auto& [cue, resident] : images_) {
      if (resident.key == update.id) {
        resident.sent = false;
      }
    }
  }
  keep_releases_ = true;
}

absl::StatusOr<OverlayFrame> UiOverlayBuilder::BuildOverlay(
    const OverlayTargetInfo& target) {
  if (before_build_) {
    before_build_(target);
  }
  if (absl::Status status = EnsureIcons(target.pixel_density); !status.ok()) {
    return status;
  }
  if (!Build(target, false)) {
    atlas_.Reset();
    Build(target, true);
  }
  CollectAtlasUpdates();
  CollectImageUpdates();
  return OverlayFrame{.vertices = vertices_,
                      .batches = batches_,
                      .atlas_updates = updates_,
                      .image_updates = image_updates_,
                      .released_images = released_images_,
                      .glass = glass_};
}

}
