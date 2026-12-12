#ifndef LUX_DESKTOP_UI_CAPTION_FONTS_H_
#define LUX_DESKTOP_UI_CAPTION_FONTS_H_

#include <cstddef>
#include <memory>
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
    std::unique_ptr<FontFace> rasteriser;
    std::unique_ptr<TextShaper> shaper;
    mutable bool reported_missing_glyph = false;

    [[nodiscard]] ShapedText Shape(std::string_view text,
                                   TextDirection direction,
                                   const TextShaper& fallback) const;
  };

  explicit CaptionFonts(CaptionFontAttachments attachments);

  [[nodiscard]] const CaptionFontAttachments& Attachments() const {
    return attachments_;
  }
  [[nodiscard]] const Face* Match(std::string_view family, bool bold,
                                  bool italic) const;
  [[nodiscard]] const Face* Find(std::size_t id) const;

 private:
  CaptionFontAttachments attachments_;
  std::vector<Face> faces_;
  mutable bool reported_fallback_ = false;
  mutable bool reported_style_fallback_ = false;
};

}

#endif
