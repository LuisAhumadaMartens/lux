#include "lux/desktop_ui/icons.h"

#include <array>
#include <string_view>

#include "lux/desktop_ui/embedded_icons.h"
#include "lux/desktop_ui/generated/icon_atlas_config.h"
#include "lux/desktop_ui/generated/icon_ids.h"
#include "lux/desktop_ui/structure.h"

namespace lux::desktop_ui {

static_assert(kIconAtlasSize == kGeneratedAtlasSize);
static_assert(kIconCellSize == kGeneratedCellSize);
static_assert(kIconCellsPerRow == kGeneratedCellsPerRow);
static_assert(kIconGlyphSize == kGeneratedGlyphSize);
static_assert(kIconSdfSpread == kGeneratedSdfSpread);
static_assert(kIconGridUnits == kGeneratedGridUnits);

IconId IconFromToken(std::string_view token) {
  struct Entry {
    std::string_view token;
    IconId icon;
  };
  static constexpr auto kEntries = std::to_array<Entry>({
#include "generated/icon_tokens.inc"
  });
  for (const Entry& entry : kEntries) {
    if (entry.token == token) {
      return entry.icon;
    }
  }
  return IconId::kDot;
}

IconSdfAtlas::IconSdfAtlas()
    : pixels_(EmbeddedIconsData().begin(), EmbeddedIconsData().end()) {}

IconAtlasCell IconSdfAtlas::Cell(IconId icon) {
  const int index = static_cast<int>(icon);
  const auto atlas = static_cast<float>(kIconAtlasSize);
  const int column_index = index % kIconCellsPerRow;
  const int row_index = index / kIconCellsPerRow;
  const auto column = static_cast<float>(column_index);
  const auto row = static_cast<float>(row_index);
  const auto cell = static_cast<float>(kIconCellSize);
  return IconAtlasCell{.u0 = column * cell / atlas,
                       .v0 = row * cell / atlas,
                       .u1 = (column + 1) * cell / atlas,
                       .v1 = (row + 1) * cell / atlas};
}

float IconSdfAtlas::CellScale() {
  return static_cast<float>(kIconCellSize) / static_cast<float>(kIconGlyphSize);
}

}
