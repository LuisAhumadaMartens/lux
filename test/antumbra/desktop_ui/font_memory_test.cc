#include "lux/desktop_ui/font_memory.h"

#include <freetype/ftsystem.h>
#include <freetype/fttypes.h>

#include <cstddef>
#include <cstdint>
#include <memory>

#include "gtest/gtest.h"
#include "lux/desktop_ui/embedded_font.h"
#include "lux/desktop_ui/font_face.h"
#include "lux/desktop_ui/text_shaper.h"

namespace lux::desktop_ui {
namespace {

TEST(FontMemoryTest, ResizingPreservesDataAndRecoversCapacity) {
  FontMemory allocator(1024);
  FT_Memory memory = allocator.NativeHandle();
  auto* first = static_cast<std::uint8_t*>(memory->alloc(memory, 128));
  ASSERT_NE(first, nullptr);
  EXPECT_EQ(reinterpret_cast<std::uintptr_t>(first) % alignof(std::max_align_t),
            0U);
  *first = 23;
  EXPECT_EQ(memory->realloc(memory, 128, 1024, first), nullptr);
  EXPECT_EQ(*first, 23U);
  auto* grown =
      static_cast<std::uint8_t*>(memory->realloc(memory, 128, 512, first));
  ASSERT_NE(grown, nullptr);
  EXPECT_EQ(*grown, 23U);
  auto* shrunk =
      static_cast<std::uint8_t*>(memory->realloc(memory, 512, 64, grown));
  ASSERT_NE(shrunk, nullptr);
  EXPECT_EQ(*shrunk, 23U);
  void* second = memory->alloc(memory, 840);
  ASSERT_NE(second, nullptr);
  memory->free(memory, shrunk);
  memory->free(memory, second);
}

TEST(FontMemoryTest, ChargesOneAlignedHeaderForEachSmallAllocation) {
  constexpr std::size_t kLimit = 2 * (alignof(std::max_align_t) + 1);
  FontMemory allocator(kLimit);
  FT_Memory memory = allocator.NativeHandle();
  void* first = memory->alloc(memory, 1);
  ASSERT_NE(first, nullptr);
  void* second = memory->alloc(memory, 1);
  ASSERT_NE(second, nullptr);
  EXPECT_EQ(memory->alloc(memory, 1), nullptr);
  memory->free(memory, first);
  memory->free(memory, second);
}

TEST(FontMemoryTest, FreeTypeReturnsSharedCapacityWhenAFaceIsDestroyed) {
  constexpr std::size_t kLimit = std::size_t{1} << 20;
  const auto allocator = std::make_shared<FontMemory>(kLimit);
  FT_Memory memory = allocator->NativeHandle();
  constexpr auto kRequest = static_cast<FT_Long>(kLimit - 128);
  {
    const auto opened = FontFace::Create(EmbeddedFontData(), 0, allocator);
    ASSERT_TRUE(opened.ok()) << opened.status();
    EXPECT_EQ(memory->alloc(memory, kRequest), nullptr);
  }
  void* all = memory->alloc(memory, kRequest);
  ASSERT_NE(all, nullptr);
  EXPECT_FALSE(FontFace::Create(EmbeddedFontData(), 0, allocator).ok());
  memory->free(memory, all);
  EXPECT_TRUE(FontFace::Create(EmbeddedFontData(), 0, allocator).ok());
}

TEST(FontFaceTest, BoundsOutlineWorkIndependentlyOfGlyphDimensions) {
  EXPECT_TRUE(FitsGlyphOutlineBudget(4096, 512));
  EXPECT_FALSE(FitsGlyphOutlineBudget(4097, 1));
  EXPECT_FALSE(FitsGlyphOutlineBudget(2052, 513));
}

TEST(FontFaceTest, SpaceAdvancesWithoutAPaintedGlyph) {
  const auto shaper = TextShaper::Create(EmbeddedFontData());
  ASSERT_TRUE(shaper.ok()) << shaper.status();
  const auto shaped = (*shaper)->Shape(" ", TextDirection::kLeftToRight);
  ASSERT_EQ(shaped.glyphs.size(), 1U);
  EXPECT_GT(shaped.advance, 0);
  const auto face =
      FontFace::Create(EmbeddedFontData(), 0, std::make_shared<FontMemory>());
  ASSERT_TRUE(face.ok()) << face.status();
  const auto bitmap = (*face)->Rasterise(shaped.glyphs.front().glyph, 24);
  ASSERT_TRUE(bitmap.has_value());
  EXPECT_EQ(bitmap->width, 0);
  EXPECT_EQ(bitmap->height, 0);
  EXPECT_TRUE(bitmap->pixels.empty());
}

}
}
