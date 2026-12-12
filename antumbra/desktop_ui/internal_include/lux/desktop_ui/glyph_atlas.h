#ifndef LUX_DESKTOP_UI_GLYPH_ATLAS_H_
#define LUX_DESKTOP_UI_GLYPH_ATLAS_H_

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <tuple>
#include <vector>

#include "absl/status/statusor.h"
#include "lux/desktop_ui/font_face.h"

namespace lux::desktop_ui {

struct AtlasGlyph {
  int width = 0;
  int height = 0;
  int left = 0;
  int top = 0;
  float u0 = 0;
  float v0 = 0;
  float u1 = 0;
  float v1 = 0;
};

struct AtlasRegion {
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;

  friend bool operator==(const AtlasRegion&, const AtlasRegion&) = default;
};

class GlyphAtlas {
 public:
  explicit GlyphAtlas(int size);

  [[nodiscard]] absl::StatusOr<AtlasGlyph> Lookup(const FontFace& font,
                                                  std::uint32_t glyph,
                                                  float pixel_size,
                                                  std::size_t face_id = 0);
  void Reset();

  [[nodiscard]] int Size() const { return size_; }
  [[nodiscard]] const std::vector<std::uint8_t>& Pixels() const {
    return pixels_;
  }
  [[nodiscard]] bool Dirty() const { return dirty_.has_value(); }
  [[nodiscard]] const std::optional<AtlasRegion>& DirtyRegion() const {
    return dirty_;
  }
  void ClearDirty() { dirty_.reset(); }
  [[nodiscard]] std::size_t GlyphCount() const { return glyphs_.size(); }

 private:
  using Key = std::tuple<std::size_t, std::uint32_t, std::int32_t>;

  bool Reserve(int width, int height, int& x, int& y);
  void MarkDirty(const AtlasRegion& region);

  int size_;
  std::vector<std::uint8_t> pixels_;
  std::map<Key, absl::StatusOr<AtlasGlyph>> glyphs_;
  int cursor_x_ = 0;
  int cursor_y_ = 0;
  int row_height_ = 0;
  std::optional<AtlasRegion> dirty_;
};

}

#endif
