#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <span>
#include <vector>

#include "fuzz_target.h"
#include "lux/desktop_ui/caption_fonts.h"
#include "lux/desktop_ui/embedded_font.h"
#include "lux/desktop_ui/font_face.h"
#include "lux/desktop_ui/structure.h"
#include "lux/desktop_ui/text_shaper.h"
#include "penumbra/interface/shared_bytes.h"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                      std::size_t size) {
  constexpr std::size_t kMaxInputBytes = std::size_t{256} << 10;
  if (size > kMaxInputBytes) {
    return 0;
  }
  const auto attachments =
      std::make_shared<std::vector<penumbra::SharedBytes>>();
  attachments->push_back(penumbra::SharedBytes::Copy({data, size}));
  const lux::desktop_ui::CaptionFonts fonts(attachments);
  const auto* face = fonts.Find(1);
  if (face == nullptr) {
    return 0;
  }
  const auto fallback =
      lux::desktop_ui::TextShaper::Create(lux::desktop_ui::EmbeddedFontData());
  if (!fallback.ok()) {
    std::abort();
  }
  const auto shaped = face->Shape(
      "Xx", lux::desktop_ui::TextDirection::kLeftToRight, **fallback);
  const std::span glyphs(shaped.glyphs);
  constexpr std::size_t kMaxGlyphs = 8;
  for (const auto& glyph : glyphs.first(std::min(glyphs.size(), kMaxGlyphs))) {
    if (glyph.face_id == face->id) {
      const auto bitmap = face->rasteriser->Rasterise(glyph.glyph, 24.0F);
      if (bitmap && (bitmap->width < 0 || bitmap->height < 0 ||
                     bitmap->width > lux::desktop_ui::kGlyphAtlasSize ||
                     bitmap->height > lux::desktop_ui::kGlyphAtlasSize ||
                     bitmap->pixels.size() !=
                         static_cast<std::size_t>(bitmap->width) *
                             static_cast<std::size_t>(bitmap->height))) {
        std::abort();
      }
    }
  }
  return 0;
}
