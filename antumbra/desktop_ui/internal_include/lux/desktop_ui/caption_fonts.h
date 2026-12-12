#ifndef LUX_DESKTOP_UI_CAPTION_FONTS_H_
#define LUX_DESKTOP_UI_CAPTION_FONTS_H_

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "lux/desktop_ui/font_face.h"
#include "lux/desktop_ui/text_shaper.h"
#include "penumbra/interface/shared_bytes.h"

namespace lux::desktop_ui {

using CaptionFontAttachments =
    std::shared_ptr<const std::vector<penumbra::SharedBytes>>;

class CaptionFonts {
 public:
  struct Face {
    std::size_t id;
    std::vector<std::string> families;
    std::unique_ptr<FontFace> rasteriser;
    std::unique_ptr<TextShaper> shaper;
    mutable bool reported_shaping_fallback = false;
    mutable bool reported_invalid_outline = false;

    [[nodiscard]] bool SupportsRun(std::string_view text) const;
    [[nodiscard]] ShapedText Shape(std::string_view text,
                                   TextDirection direction,
                                   const TextShaper& fallback) const;

   private:
    void WarnShapingFallback() const;
  };

  explicit CaptionFonts(CaptionFontAttachments attachments);

  [[nodiscard]] const CaptionFontAttachments& Attachments() const {
    return attachments_;
  }
  [[nodiscard]] const Face* Match(std::string_view family, bool bold,
                                  bool italic) const;
  [[nodiscard]] const Face* Find(std::size_t id) const;

 private:
  [[nodiscard]] const std::vector<Face>& Faces() const;
  CaptionFontAttachments attachments_;
  mutable std::optional<std::vector<Face>> faces_;
  mutable bool reported_fallback_ = false;
  mutable bool reported_style_fallback_ = false;
};

}

#endif
