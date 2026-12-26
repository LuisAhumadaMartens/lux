#ifndef LUX_DESKTOP_UI_OVERLAY_BUILDER_H_
#define LUX_DESKTOP_UI_OVERLAY_BUILDER_H_

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "lux/desktop_ui/caption_fonts.h"
#include "lux/desktop_ui/draw_list.h"
#include "lux/desktop_ui/font_face.h"
#include "lux/desktop_ui/glyph_atlas.h"
#include "lux/desktop_ui/icons.h"
#include "lux/desktop_ui/structure.h"
#include "lux/desktop_ui/system_fallback.h"
#include "penumbra/desktop/video/overlay_frame.h"
#include "umbra/player/text_track.h"
#include "umbra/theme/svg_icon.h"

namespace lux::desktop_ui {

class UiOverlayBuilder final : public penumbra::desktop::OverlaySource {
 public:
  static absl::StatusOr<std::shared_ptr<UiOverlayBuilder>> Create(
      std::shared_ptr<const FontFace> font,
      int glyph_atlas_size = kGlyphAtlasSize);

  ~UiOverlayBuilder() override = default;
  UiOverlayBuilder(const UiOverlayBuilder&) = delete;
  UiOverlayBuilder& operator=(const UiOverlayBuilder&) = delete;

  void SetDrawList(DrawList list,
                   std::shared_ptr<const CaptionFonts> fonts = nullptr);
  void SetInterfaceFaces(
      std::shared_ptr<const FontFace> primary,
      std::shared_ptr<const FontFace> system,
      std::shared_ptr<const SystemFallback> fallback = nullptr);
  using BeforeBuild =
      std::function<void(const penumbra::desktop::OverlayTargetInfo&)>;

  void SetBeforeBuild(BeforeBuild before_build) {
    before_build_ = std::move(before_build);
  }

  absl::Status SetIcons(IconSet icons);
  absl::Status RedrawIcon(IconId icon, const umbra::theme::SvgIcon& source);

  absl::StatusOr<penumbra::desktop::OverlayFrame> BuildOverlay(
      const penumbra::desktop::OverlayTargetInfo& target) override;
  void DiscardOverlay() override;

  [[nodiscard]] std::size_t VertexCount() const { return vertices_.size(); }
  [[nodiscard]] std::size_t BatchCount() const { return batches_.size(); }
  [[nodiscard]] std::size_t AtlasGlyphCount() const {
    return atlas_.GlyphCount();
  }
  [[nodiscard]] std::size_t ResidentImageCount() const {
    return images_.size();
  }

 private:
  struct Quad {
    float centre_x = 0;
    float centre_y = 0;
    float left = 0;
    float top = 0;
    float right = 0;
    float bottom = 0;
    float u0 = 0;
    float v0 = 0;
    float u1 = 0;
    float v1 = 0;
  };

  struct ResidentImage {
    std::shared_ptr<const umbra::player::BitmapCue> cue;
    std::uint64_t key = 0;
    bool sent = false;
    bool used = false;
  };

  struct Motion {
    Affine transform;
    float opacity = 1.0F;
  };

  UiOverlayBuilder(std::shared_ptr<const FontFace> font, int glyph_atlas_size,
                   IconSet icons);

  bool Build(const penumbra::desktop::OverlayTargetInfo& target,
             bool allow_failure);
  void AppendBox(const RoundedRectCommand& box, float density);
  void AppendIcon(const IconCommand& icon, float density);
  void PushMotion(const PushMotionCommand& command, float density);
  [[nodiscard]] Rect Moved(const Rect& rect, float density) const;
  bool AppendGlyph(const GlyphCommand& glyph, float density,
                   bool allow_failure);
  void AppendQuad(const Quad& quad,
                  const penumbra::desktop::OverlayVertex& prototype);
  void CloseBatch(const penumbra::desktop::PixelRect& scissor);
  void SelectImage(std::uint64_t key,
                   const penumbra::desktop::PixelRect& scissor);
  std::uint64_t ImageKeyFor(
      const std::shared_ptr<const umbra::player::BitmapCue>& image);
  void AppendImage(const ImageCommand& image, float density);
  [[nodiscard]] penumbra::desktop::OverlayVertexRange AppendGlassBackdrop(
      const Rect& rect, float density, const penumbra::desktop::PixelRect& box);
  [[nodiscard]] penumbra::desktop::OverlayVertexRange AppendGlassSolid(
      const Rect& rect, const Rgba& colour, float density);
  void AppendGlass(const GlassCommand& glass,
                   const penumbra::desktop::OverlayTargetInfo& target,
                   const penumbra::desktop::PixelRect& scissor);
  void ApplyUnbatched(const DrawCommand& command,
                      const penumbra::desktop::OverlayTargetInfo& target,
                      const penumbra::desktop::PixelRect& scissor);
  void CollectImageUpdates();
  absl::Status EnsureIcons(float density);
  void CollectAtlasUpdates();

  std::shared_ptr<const FontFace> font_;
  std::shared_ptr<const FontFace> system_font_;
  std::shared_ptr<const SystemFallback> system_fallback_;
  std::shared_ptr<const CaptionFonts> caption_fonts_;
  GlyphAtlas atlas_;
  IconSet icon_set_;
  std::optional<IconCoverageAtlas> icons_;
  DrawList draw_list_;
  std::vector<Motion> motions_;
  std::size_t spare_used_ = 0;
  bool short_of_cells_ = false;
  BeforeBuild before_build_;
  std::vector<penumbra::desktop::OverlayVertex> vertices_;
  std::vector<penumbra::desktop::OverlayBatch> batches_;
  std::vector<penumbra::desktop::OverlayGlass> glass_;
  std::vector<penumbra::desktop::OverlayAtlasUpdate> updates_;
  std::vector<std::uint8_t> glyph_region_;
  std::vector<std::uint8_t> icon_region_;
  std::map<const umbra::player::BitmapCue*, ResidentImage> images_;
  std::vector<std::vector<std::uint8_t>> image_pixels_;
  std::vector<penumbra::desktop::OverlayImageUpdate> image_updates_;
  std::vector<std::uint64_t> released_images_;
  std::uint64_t next_image_key_ = 1;
  std::uint64_t batch_image_ = 0;
  std::uint32_t batch_start_ = 0;
  bool icons_sent_ = false;
  bool glyphs_sent_ = false;
  bool keep_releases_ = false;
};

}

#endif
