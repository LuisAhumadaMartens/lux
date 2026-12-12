#include "lux/desktop_ui/font_face.h"

#include <SDL3/SDL_stdinc.h>
#include <freetype/freetype.h>
#include <freetype/ftimage.h>
#include <freetype/ftmodapi.h>
#include <freetype/ftoutln.h>
#include <freetype/ftparams.h>
#include <freetype/ftsnames.h>
#include <freetype/fttypes.h>
#include <freetype/ttnameid.h>
#include <freetype/tttables.h>
#include <freetype/tttags.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "lux/desktop_ui/font_memory.h"
#include "lux/desktop_ui/structure.h"

namespace lux::desktop_ui {
namespace {

constexpr FT_F26Dot6 kSubpixelUnits = 64;
constexpr FT_UInt kBaseResolution = 72;
constexpr std::size_t kMaxFamilyBytes = 512;

std::string DecodeFamily(const FT_SfntName& name) {
  const bool unicode = name.platform_id == TT_PLATFORM_APPLE_UNICODE ||
                       (name.platform_id == TT_PLATFORM_MICROSOFT &&
                        (name.encoding_id == TT_MS_ID_UNICODE_CS ||
                         name.encoding_id == TT_MS_ID_UCS_4));
  if (!unicode ||
      (name.name_id != TT_NAME_ID_FONT_FAMILY &&
       name.name_id != TT_NAME_ID_TYPOGRAPHIC_FAMILY) ||
      name.string == nullptr || name.string_len == 0 ||
      name.string_len > kMaxFamilyBytes || name.string_len % 2 != 0) {
    return {};
  }
  auto* const converter = SDL_iconv_open("UTF-8", "UTF-16BE");
  if (reinterpret_cast<std::uintptr_t>(converter) == SDL_ICONV_ERROR) {
    return {};
  }
  std::array<char, kMaxFamilyBytes + 1> utf8{};
  const char* input = reinterpret_cast<const char*>(name.string);
  std::size_t remaining = name.string_len;
  char* output = utf8.data();
  std::size_t available = kMaxFamilyBytes;
  SDL_iconv(converter, &input, &remaining, &output, &available);
  SDL_iconv_close(converter);
  *output = '\0';
  const std::string_view decoded(utf8.data());
  if (remaining != 0 || decoded.size() != kMaxFamilyBytes - available) {
    return {};
  }
  return std::string(decoded);
}

}

struct FontFace::Handles {
  Handles() = default;
  ~Handles() {
    if (face != nullptr) {
      FT_Done_Face(face);
    }
    if (library != nullptr && memory != nullptr) {
      FT_Done_Library(library);
    } else if (library != nullptr) {
      FT_Done_FreeType(library);
    }
  }
  Handles(const Handles&) = delete;
  Handles& operator=(const Handles&) = delete;

  std::shared_ptr<FontMemory> memory;
  FT_Library library = nullptr;
  FT_Face face = nullptr;
};

absl::StatusOr<std::unique_ptr<FontFace>> FontFace::Create(
    std::span<const std::uint8_t> data, std::size_t index,
    std::shared_ptr<FontMemory> memory) {
  auto handles = std::make_unique<Handles>();
  handles->memory = std::move(memory);
  if (handles->memory != nullptr) {
    if (FT_New_Library(handles->memory->NativeHandle(), &handles->library) !=
        0) {
      return absl::ResourceExhaustedError(
          "FreeType could not allocate a library");
    }
    FT_Add_Default_Modules(handles->library);
  } else if (FT_Init_FreeType(&handles->library) != 0) {
    return absl::InternalError("FreeType failed to initialise");
  }
  if (data.empty() || !std::in_range<FT_Long>(data.size()) ||
      !std::in_range<FT_Long>(index)) {
    return absl::InvalidArgumentError("Invalid font size or face index");
  }
  FT_Parameter ignore_bitmaps{FT_PARAM_TAG_IGNORE_SBIX, nullptr};
  FT_Open_Args args{};
  args.flags = FT_OPEN_MEMORY | FT_OPEN_DRIVER | FT_OPEN_PARAMS;
  args.memory_base = data.data();
  args.memory_size = static_cast<FT_Long>(data.size());
  args.num_params = 1;
  args.params = &ignore_bitmaps;
  constexpr std::array kDrivers{"truetype", "cff"};
  for (const char* driver : kDrivers) {
    args.driver = FT_Get_Module(handles->library, driver);
    FT_Face opened = nullptr;
    if (args.driver != nullptr &&
        FT_Open_Face(handles->library, &args, static_cast<FT_Long>(index),
                     &opened) == 0) {
      handles->face = opened;
      break;
    }
  }
  if (handles->face == nullptr || !FT_IS_SFNT(handles->face)) {
    return absl::InvalidArgumentError("FreeType could not open an SFNT face");
  }
  return std::unique_ptr<FontFace>(new FontFace(std::move(handles)));
}

FontFace::FontFace(std::unique_ptr<Handles> handles)
    : handles_(std::move(handles)) {}

FontFace::~FontFace() = default;

std::vector<std::string> FontFace::FamilyNames() const {
  std::vector<std::string> names;
  const char* family = handles_->face->family_name;
  if (family != nullptr && *family != '\0' &&
      std::string_view(family).size() <= kMaxFamilyBytes) {
    names.emplace_back(family);
  }
  constexpr FT_ULong kMaxNameTableBytes = FT_ULong{64} << 10;
  FT_ULong table_size = 0;
  if (FT_Load_Sfnt_Table(handles_->face, TTAG_name, 0, nullptr, &table_size) !=
          0 ||
      table_size > kMaxNameTableBytes) {
    return names;
  }
  constexpr FT_UInt kMaxNameRecords = 128;
  const FT_UInt count =
      std::min(FT_Get_Sfnt_Name_Count(handles_->face), kMaxNameRecords);
  FT_ULong remaining = kMaxNameTableBytes;
  for (FT_UInt index = 0; index < count; ++index) {
    FT_SfntName name{};
    if (FT_Get_Sfnt_Name(handles_->face, index, &name) != 0) {
      continue;
    }
    if (name.string_len > remaining) {
      break;
    }
    remaining -= name.string_len;
    std::string decoded = DecodeFamily(name);
    if (!decoded.empty() && std::ranges::find(names, decoded) == names.end()) {
      names.push_back(std::move(decoded));
    }
  }
  return names;
}

std::size_t FontFace::Count() const {
  return static_cast<std::size_t>(handles_->face->num_faces);
}

bool FontFace::Scalable() const { return FT_IS_SCALABLE(handles_->face); }

bool FontFace::Bold() const {
  return (handles_->face->style_flags & FT_STYLE_FLAG_BOLD) != 0;
}

bool FontFace::Italic() const {
  return (handles_->face->style_flags & FT_STYLE_FLAG_ITALIC) != 0;
}

std::optional<GlyphBitmap> FontFace::Rasterise(std::uint32_t glyph,
                                               float pixel_size) const {
  FT_Face face = handles_->face;
  if (!std::isfinite(pixel_size) || pixel_size <= 0 ||
      pixel_size > kGlyphAtlasSize) {
    return std::nullopt;
  }
  const auto size = static_cast<FT_F26Dot6>(
      std::lround(pixel_size * static_cast<float>(kSubpixelUnits)));
  if (size <= 0 ||
      FT_Set_Char_Size(face, 0, size, kBaseResolution, kBaseResolution) != 0) {
    return std::nullopt;
  }
  constexpr auto kLoadOutline = FT_LOAD_NO_HINTING | FT_LOAD_NO_AUTOHINT |
                                FT_LOAD_NO_BITMAP | FT_LOAD_NO_SVG;
  if (FT_Load_Glyph(face, glyph, kLoadOutline) != 0) {
    return std::nullopt;
  }
  const FT_Outline& outline = face->glyph->outline;
  if (face->glyph->format != FT_GLYPH_FORMAT_OUTLINE ||
      !FitsGlyphOutlineBudget(outline.n_points, outline.n_contours)) {
    return std::nullopt;
  }
  if (outline.n_points == 0) {
    return GlyphBitmap{};
  }
  FT_BBox bounds{};
  FT_Outline_Get_CBox(&outline, &bounds);
  const auto fits_atlas = [](FT_Pos low, FT_Pos high) {
    constexpr FT_Pos kMaxExtent = kGlyphAtlasSize * kSubpixelUnits;
    if (low < -kMaxExtent || high > kMaxExtent || high < low) {
      return false;
    }
    const auto first = std::floor(static_cast<double>(low) / kSubpixelUnits);
    const auto last = std::ceil(static_cast<double>(high) / kSubpixelUnits);
    return last - first <= kGlyphAtlasSize;
  };
  if (!fits_atlas(bounds.xMin, bounds.xMax) ||
      !fits_atlas(bounds.yMin, bounds.yMax)) {
    return std::nullopt;
  }
  if (FT_Render_Glyph(face->glyph, FT_RENDER_MODE_NORMAL) != 0) {
    return std::nullopt;
  }
  const FT_Bitmap& bitmap = face->glyph->bitmap;
  if (bitmap.width > kGlyphAtlasSize || bitmap.rows > kGlyphAtlasSize ||
      bitmap.pixel_mode != FT_PIXEL_MODE_GRAY ||
      std::cmp_less(bitmap.pitch, bitmap.width) ||
      bitmap.pitch > kGlyphAtlasSize ||
      (bitmap.buffer == nullptr && bitmap.width != 0 && bitmap.rows != 0)) {
    return std::nullopt;
  }
  GlyphBitmap result;
  result.width = static_cast<int>(bitmap.width);
  result.height = static_cast<int>(bitmap.rows);
  result.left = face->glyph->bitmap_left;
  result.top = face->glyph->bitmap_top;
  if (result.width == 0 || result.height == 0) {
    return result;
  }
  result.pixels.resize(static_cast<std::size_t>(result.width) *
                       static_cast<std::size_t>(result.height));
  const auto pitch = static_cast<std::size_t>(bitmap.pitch);
  const auto width = static_cast<std::size_t>(result.width);
  const auto rows = static_cast<std::size_t>(result.height);
  const std::span<const std::uint8_t> source(bitmap.buffer, pitch * rows);
  for (std::size_t row = 0; row < rows; ++row) {
    const std::span<const std::uint8_t> line =
        source.subspan(row * pitch, width);
    for (std::size_t column = 0; column < width; ++column) {
      result.pixels.at((row * width) + column) = line[column];
    }
  }
  return result;
}

}
