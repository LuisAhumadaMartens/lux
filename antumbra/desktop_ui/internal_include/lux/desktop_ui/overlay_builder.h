#ifndef LUX_DESKTOP_UI_OVERLAY_BUILDER_H_
#define LUX_DESKTOP_UI_OVERLAY_BUILDER_H_

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "lux/desktop_ui/caption_fonts.h"
#include "lux/desktop_ui/draw_list.h"
#include "lux/desktop_ui/font_face.h"
#include "lux/desktop_ui/glyph_atlas.h"
#include "lux/desktop_ui/icons.h"
#include "lux/desktop_ui/structure.h"
#include "penumbra/desktop/video/overlay_frame.h"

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
  void SetBeforeBuild(std::function<void()> before_build) {
    before_build_ = std::move(before_build);
  }

  absl::StatusOr<penumbra::desktop::OverlayFrame> BuildOverlay(
      const penumbra::desktop::OverlayTargetInfo& target) override;

  [[nodiscard]] std::size_t VertexCount() const { return vertices_.size(); }
  [[nodiscard]] std::size_t BatchCount() const { return batches_.size(); }
  [[nodiscard]] std::size_t AtlasGlyphCount() const {
    return atlas_.GlyphCount();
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

  UiOverlayBuilder(std::shared_ptr<const FontFace> font, int glyph_atlas_size);

  bool Build(const penumbra::desktop::OverlayTargetInfo& target,
             bool allow_failure);
  void AppendBox(const RoundedRectCommand& box, float density);
  void AppendIcon(const IconCommand& icon, float density);
  bool AppendGlyph(const GlyphCommand& glyph, float density,
                   bool allow_failure);
  void AppendQuad(const Quad& quad,
                  const penumbra::desktop::OverlayVertex& prototype);
  void CloseBatch(const penumbra::desktop::PixelRect& scissor);
  void CollectAtlasUpdates();

  std::shared_ptr<const FontFace> font_;
  std::shared_ptr<const CaptionFonts> caption_fonts_;
  GlyphAtlas atlas_;
  IconSdfAtlas icons_;
  DrawList draw_list_;
  std::function<void()> before_build_;
  std::vector<penumbra::desktop::OverlayVertex> vertices_;
  std::vector<penumbra::desktop::OverlayBatch> batches_;
  std::vector<penumbra::desktop::OverlayAtlasUpdate> updates_;
  std::vector<std::uint8_t> glyph_region_;
  std::uint32_t batch_start_ = 0;
  bool icons_sent_ = false;
  bool glyphs_sent_ = false;
};

}

#endif
