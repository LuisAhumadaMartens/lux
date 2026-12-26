#ifndef LUX_DESKTOP_UI_DRAW_LIST_H_
#define LUX_DESKTOP_UI_DRAW_LIST_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "lux/desktop_ui/caption_fonts.h"
#include "lux/desktop_ui/font_face.h"
#include "lux/desktop_ui/geometry.h"
#include "lux/desktop_ui/icons.h"
#include "penumbra/interface/port_types.h"
#include "umbra/player/text_track.h"
#include "umbra/theme/svg_icon.h"

namespace lux::desktop_ui {

struct RoundedRectCommand {
  Rect rect;
  float radius = 0;
  Rgba fill;
  float border_width = 0;
  Rgba border;
  friend bool operator==(const RoundedRectCommand&,
                         const RoundedRectCommand&) = default;
};

struct ShapeCells {
  std::size_t needed = 0;
  bool stands_in = false;
  friend bool operator==(const ShapeCells&, const ShapeCells&) = default;
};

struct IconCommand {
  Rect rect;
  IconId icon = IconId::kDot;
  Rgba color;
  std::shared_ptr<const umbra::theme::SvgIcon> shape;
  ShapeCells cells;
  friend bool operator==(const IconCommand&, const IconCommand&) = default;
};

struct GlyphCommand {
  std::uint32_t glyph = 0;
  Point origin;
  float font_size = 0;
  Rgba color;
  std::size_t face_id = 0;
  GlyphStyle style;
  friend bool operator==(const GlyphCommand&, const GlyphCommand&) = default;
};

struct ImageCommand {
  Rect rect;
  std::shared_ptr<const umbra::player::BitmapCue> image;
  float opacity = 1.0F;
  friend bool operator==(const ImageCommand&, const ImageCommand&) = default;
};

struct GlassCommand {
  Rect rect;
  penumbra::VideoFilterStack filter;
  std::optional<float> blur_radius;
  Rgba tint;
  Rgba fallback;
  float opacity = 1.0F;
  friend bool operator==(const GlassCommand&, const GlassCommand&) = default;
};

struct PushClipCommand {
  Rect rect;
  friend bool operator==(const PushClipCommand&,
                         const PushClipCommand&) = default;
};

struct PopClipCommand {
  friend bool operator==(const PopClipCommand&,
                         const PopClipCommand&) = default;
};

struct PushMotionCommand {
  Affine transform;
  float opacity = 1.0F;
  friend bool operator==(const PushMotionCommand&,
                         const PushMotionCommand&) = default;
};

struct PopMotionCommand {
  friend bool operator==(const PopMotionCommand&,
                         const PopMotionCommand&) = default;
};

using DrawCommand =
    std::variant<RoundedRectCommand, IconCommand, GlyphCommand, ImageCommand,
                 PushClipCommand, PopClipCommand, GlassCommand,
                 PushMotionCommand, PopMotionCommand>;

class DrawList {
 public:
  DrawList() = default;
  explicit DrawList(CaptionFontAttachments attachments);

  void FillRoundedRect(const Rect& rect, float radius, const Rgba& fill);
  void StrokeRoundedRect(const Rect& rect, float radius, float width,
                         const Rgba& border);
  void FillAndStrokeRoundedRect(const Rect& rect, float radius,
                                const Rgba& fill, float width,
                                const Rgba& border);
  void DrawIcon(const Rect& rect, IconId icon, const Rgba& color);
  void DrawShape(const Rect& rect, IconId icon,
                 std::shared_ptr<const umbra::theme::SvgIcon> shape,
                 const Rgba& color, const ShapeCells& cells);
  void PushMotion(const Affine& transform, float opacity);
  void PopMotion();
  void DrawGlyph(std::uint32_t glyph, Point origin, float font_size,
                 const Rgba& color, std::size_t face_id = 0,
                 GlyphStyle style = {});
  void DrawImage(const Rect& rect,
                 std::shared_ptr<const umbra::player::BitmapCue> image,
                 float opacity = 1.0F);
  void DrawGlass(const GlassCommand& glass);
  void PushClip(const Rect& rect);
  void PopClip();

  [[nodiscard]] const std::vector<DrawCommand>& Commands() const {
    return commands_;
  }
  [[nodiscard]] std::size_t Size() const { return commands_.size(); }
  [[nodiscard]] bool Empty() const { return commands_.empty(); }
  [[nodiscard]] std::string Describe() const;

  friend bool operator==(const DrawList&, const DrawList&) = default;

 private:
  CaptionFontAttachments caption_fonts_;
  std::vector<DrawCommand> commands_;
};

}

#endif
