#ifndef LUX_DESKTOP_UI_FONT_FACE_H_
#define LUX_DESKTOP_UI_FONT_FACE_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "absl/status/statusor.h"

namespace lux::desktop_ui {

class FontMemory;

constexpr bool FitsGlyphOutlineBudget(std::size_t points,
                                      std::size_t contours) {
  constexpr std::size_t kMaxPoints = 4096;
  constexpr std::size_t kMaxContours = 512;
  return points <= kMaxPoints && contours <= kMaxContours;
}

struct GlyphBitmap {
  int width = 0;
  int height = 0;
  int left = 0;
  int top = 0;
  std::vector<std::uint8_t> pixels;
};

class FontFace {
 public:
  static absl::StatusOr<std::unique_ptr<FontFace>> Create(
      std::span<const std::uint8_t> data, std::size_t index = 0,
      std::shared_ptr<FontMemory> memory = nullptr);

  ~FontFace();
  FontFace(const FontFace&) = delete;
  FontFace& operator=(const FontFace&) = delete;

  [[nodiscard]] std::vector<std::string> FamilyNames() const;
  [[nodiscard]] std::size_t Count() const;
  [[nodiscard]] bool Scalable() const;
  [[nodiscard]] bool Bold() const;
  [[nodiscard]] bool Italic() const;
  [[nodiscard]] std::optional<GlyphBitmap> Rasterise(std::uint32_t glyph,
                                                     float pixel_size) const;

 private:
  struct Handles;

  explicit FontFace(std::unique_ptr<Handles> handles);

  std::unique_ptr<Handles> handles_;
};

}

#endif
