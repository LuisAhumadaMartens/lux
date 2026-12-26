#include <SDL3/SDL_events.h>
#include <SDL3/SDL_keycode.h>
#include <SDL3/SDL_mouse.h>
#include <SDL3/SDL_touch.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <numbers>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "committed_theme.h"
#include "driver_harness.h"
#include "fake_system_fonts.h"
#include "harness.h"
#include "lux/desktop_ui/animation.h"
#include "lux/desktop_ui/caption_fonts.h"
#include "lux/desktop_ui/compose.h"
#include "lux/desktop_ui/desktop_theme.h"
#include "lux/desktop_ui/draw_list.h"
#include "lux/desktop_ui/embedded_font.h"
#include "lux/desktop_ui/font_face.h"
#include "lux/desktop_ui/generated/icon_ids.h"
#include "lux/desktop_ui/geometry.h"
#include "lux/desktop_ui/glyph_atlas.h"
#include "lux/desktop_ui/icons.h"
#include "lux/desktop_ui/input_translator.h"
#include "lux/desktop_ui/interface_fonts.h"
#include "lux/desktop_ui/layout.h"
#include "lux/desktop_ui/motion.h"
#include "lux/desktop_ui/overlay_builder.h"
#include "lux/desktop_ui/strings.h"
#include "lux/desktop_ui/structure.h"
#include "lux/desktop_ui/style.h"
#include "lux/desktop_ui/system_fallback.h"
#include "lux/desktop_ui/text_shaper.h"
#include "lux/desktop_ui/text_wrap.h"
#include "lux/desktop_ui/theme_animator.h"
#include "penumbra/desktop/video/overlay_frame.h"
#include "penumbra/desktop/video/video_geometry.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/shared_bytes.h"
#include "penumbra/interface/system_fonts.h"
#include "scenarios.h"
#include "theme_fixture.h"
#include "umbra/observability/log.h"
#include "umbra/player/ass_parser.h"
#include "umbra/player/text_track.h"
#include "umbra/player/webvtt_parser.h"
#include "umbra/settings/platform.h"
#include "umbra/settings/settings_keys.h"
#include "umbra/settings/store.h"
#include "umbra/text/caption_preferences.h"
#include "umbra/text/ttml_parser.h"
#include "umbra/theme/animation.h"
#include "umbra/theme/colour.h"
#include "umbra/theme/layout.h"
#include "umbra/theme/resolver.h"
#include "umbra/theme/svg_icon.h"
#include "umbra/ui/effect.h"
#include "umbra/ui/input.h"
#include "umbra/ui/keyboard_map.h"
#include "umbra/ui/player_menu.h"
#include "umbra/ui/state.h"
#include "umbra/ui/types.h"
#include "umbra/ui/ui_player.h"
#include "umbra/ui/view_model.h"

namespace lux::desktop_ui {
namespace {

const TextShaper& Shaper() {
  static const std::unique_ptr<TextShaper> shaper =
      *TextShaper::Create(EmbeddedFontData());
  return *shaper;
}

float Advance(const std::string& text) {
  return Shaper().Shape(text, TextDirection::kLeftToRight).advance;
}

template <typename T>
bool Contains(const std::vector<umbra::ui::Input>& inputs) {
  return std::ranges::any_of(inputs, [](const umbra::ui::Input& input) {
    const auto* intent = std::get_if<umbra::ui::Intent>(&input);
    return intent != nullptr && std::holds_alternative<T>(*intent);
  });
}

std::vector<umbra::ui::Input> Release(InputTranslator& translator,
                                      SDL_Event& event, const Layout& layout,
                                      bool chrome_visible,
                                      std::span<const std::string> devices) {
  event.type = SDL_EVENT_MOUSE_BUTTON_UP;
  auto inputs =
      translator.Translate(event, layout, chrome_visible, false, devices);
  if (event.button.which == SDL_TOUCH_MOUSEID) {
    EXPECT_TRUE(inputs.empty());
    event.type = SDL_EVENT_FINGER_UP;
    inputs =
        translator.Translate(event, layout, chrome_visible, false, devices);
  }
  return inputs;
}

TEST(TextShapingTest, ShapesLatinTextIntoOneGlyphPerLetter) {
  const ShapedText shaped = Shaper().Shape("Play", TextDirection::kLeftToRight);
  EXPECT_EQ(shaped.glyphs.size(), 4U);
  EXPECT_GT(shaped.advance, 0.0F);
  for (std::size_t index = 0; index < shaped.glyphs.size(); ++index) {
    EXPECT_EQ(shaped.glyphs.at(index).cluster, index);
    EXPECT_NE(shaped.glyphs.at(index).glyph, 0U);
  }
}

TEST(TextShapingTest, AppliesKerningFromTheFont) {
  const float pair = Advance("AV");
  const float separate = Advance("A") + Advance("V");
  EXPECT_LT(pair, separate);
}

TEST(TextShapingTest, TabularNumbersKeepDigitsTheSameWidth) {
  EXPECT_FLOAT_EQ(Advance("1"), Advance("0"));
  EXPECT_FLOAT_EQ(Advance("1:11"), Advance("0:00"));
}

TEST(TextShapingTest, RightToLeftDirectionReversesTheVisualOrder) {
  const ShapedText ltr = Shaper().Shape("abc", TextDirection::kLeftToRight);
  const ShapedText rtl = Shaper().Shape("abc", TextDirection::kRightToLeft);
  ASSERT_EQ(rtl.glyphs.size(), 3U);
  EXPECT_EQ(ltr.glyphs.front().cluster, 0U);
  EXPECT_EQ(rtl.glyphs.front().cluster, 2U);
  EXPECT_EQ(rtl.glyphs.front().glyph, ltr.glyphs.back().glyph);
  EXPECT_NEAR(rtl.advance, ltr.advance, 0.05F);
}

TEST(TextShapingTest, TopToBottomDirectionAdvancesAlongTheColumn) {
  const ShapedText shaped = Shaper().Shape("abc", TextDirection::kTopToBottom);
  ASSERT_EQ(shaped.glyphs.size(), 3U);
  EXPECT_EQ(shaped.direction, TextDirection::kTopToBottom);
  float total = 0;
  for (const ShapedGlyph& glyph : shaped.glyphs) {
    EXPECT_FLOAT_EQ(glyph.x_advance, 0.0F);
    EXPECT_GT(glyph.y_advance, 0.0F);
    EXPECT_LT(glyph.x_offset, 0.0F);
    total += glyph.y_advance;
  }
  EXPECT_FLOAT_EQ(shaped.advance, total);
}

TEST(TextShapingTest, HorizontalDirectionsLeaveTheColumnAdvanceAtZero) {
  for (const TextDirection direction :
       {TextDirection::kLeftToRight, TextDirection::kRightToLeft}) {
    for (const ShapedGlyph& glyph : Shaper().Shape("abc", direction).glyphs) {
      EXPECT_FLOAT_EQ(glyph.y_advance, 0.0F);
    }
  }
}

TEST(TextShapingTest, EmptyTextShapesToNothing) {
  const ShapedText shaped = Shaper().Shape("", TextDirection::kLeftToRight);
  EXPECT_TRUE(shaped.glyphs.empty());
  EXPECT_FLOAT_EQ(shaped.advance, 0.0F);
}

TEST(TextShapingTest, KeepsEveryGlyphInALongAsciiRun) {
  const std::string text(4096, 'A');
  const auto shaped = Shaper().Shape(text, TextDirection::kAuto);
  EXPECT_EQ(shaped.direction, TextDirection::kLeftToRight);
  EXPECT_EQ(shaped.glyphs.size(), text.size());
}

TEST(TextShapingTest, MetricsDescribeAnEmBox) {
  const FontMetrics metrics = Shaper().Metrics();
  EXPECT_GT(metrics.ascent, 0.5F);
  EXPECT_GT(metrics.descent, 0.0F);
  EXPECT_LT(metrics.ascent + metrics.descent, 1.6F);
}

CaptionFontAttachments InterAttachment() {
  return std::make_shared<const std::vector<penumbra::SharedBytes>>(
      std::vector{penumbra::SharedBytes::Copy(EmbeddedFontData())});
}

TEST(CaptionFontsTest, MatchesFamilyAndUsesBundledGlyphsForMissingClusters) {
  const CaptionFonts fonts(InterAttachment());
  const auto* face = fonts.Match("iNtEr", false, false);
  ASSERT_NE(face, nullptr);
  EXPECT_EQ(fonts.Find(face->id), face);
  for (const auto direction :
       {TextDirection::kLeftToRight, TextDirection::kRightToLeft}) {
    const auto shaped = face->Shape("A\U000F0000B", direction, Shaper());
    ASSERT_EQ(shaped.glyphs.size(), 3U);
    EXPECT_EQ(shaped.glyphs.front().face_id, face->id);
    EXPECT_EQ(shaped.glyphs.at(1).face_id, 0U);
    EXPECT_EQ(shaped.glyphs.at(1).cluster, 1U);
    EXPECT_EQ(shaped.glyphs.back().face_id, face->id);
  }
}

TEST(CaptionFontsTest, SkipsAnIncompleteFontAndUsesTheNextAttachment) {
  const auto attachments =
      std::make_shared<const std::vector<penumbra::SharedBytes>>(
          std::vector{penumbra::SharedBytes::Copy(EmbeddedFontData().first(4)),
                      penumbra::SharedBytes::Copy(EmbeddedFontData())});
  const CaptionFonts fonts(attachments);
  EXPECT_NE(fonts.Match("Inter", false, false), nullptr);
  EXPECT_EQ(fonts.Find(2), nullptr);
}

TEST(CaptionFontsTest, InvalidCollectionDirectoriesLeaveTheNextFontItsBudget) {
  const std::vector<std::uint8_t> header{'t', 't', 'c', 'f', 0, 1,
                                         0,   0,   0,   0,   0, 64};
  auto oversized = header;
  oversized.back() = 65;
  oversized.resize(header.size() + (65 * sizeof(std::uint32_t)));
  auto missing_signature_fields = header;
  missing_signature_fields.at(5) = 2;
  missing_signature_fields.resize(header.size() + (64 * sizeof(std::uint32_t)));
  for (const auto& directory : {header, oversized, missing_signature_fields}) {
    const auto attachments =
        std::make_shared<const std::vector<penumbra::SharedBytes>>(
            std::vector{penumbra::SharedBytes::Copy(directory),
                        penumbra::SharedBytes::Copy(EmbeddedFontData())});
    const CaptionFonts fonts(attachments);
    ASSERT_NE(fonts.Match("Inter", false, false), nullptr);
    EXPECT_EQ(fonts.Find(2), nullptr);
  }
}

TEST(CaptionFontsTest, ShapesLongRunsWithTheBundledFace) {
  const CaptionFonts fonts(InterAttachment());
  const auto* face = fonts.Match("Inter", false, false);
  ASSERT_NE(face, nullptr);
  std::string text(4096, 'A');
  const auto attached = face->Shape(text, TextDirection::kAuto, Shaper());
  ASSERT_EQ(attached.glyphs.size(), text.size());
  EXPECT_EQ(attached.glyphs.back().face_id, face->id);
  text += 'A';
  const auto bundled = face->Shape(text, TextDirection::kRightToLeft, Shaper());
  EXPECT_EQ(bundled.direction, TextDirection::kRightToLeft);
  ASSERT_EQ(bundled.glyphs.size(), text.size());
  EXPECT_EQ(bundled.glyphs.front().cluster, text.size() - 1);
  EXPECT_TRUE(std::ranges::all_of(bundled.glyphs, [](const ShapedGlyph& glyph) {
    return glyph.face_id == 0;
  }));
}

TEST(CaptionFontsTest, UnavailableFamiliesReportFallbackOncePerCollection) {
  class CapturingSink final : public umbra::observability::Sink {
   public:
    void Write(const umbra::observability::LogRecord& record) override {
      if (record.message ==
          "ASS caption font unavailable; using the bundled fallback") {
        ++warnings;
      }
    }
    int warnings = 0;
  };
  const auto sink = std::make_shared<CapturingSink>();
  umbra::observability::SetSink(sink);
  for (int playback = 0; playback < 2; ++playback) {
    const CaptionFonts fonts(nullptr);
    EXPECT_EQ(fonts.Match("Missing", false, false), nullptr);
    EXPECT_EQ(fonts.Match("Missing", false, false), nullptr);
  }
  umbra::observability::SetSink(nullptr);
  EXPECT_EQ(sink->warnings, 2);
}

TEST(GlyphAtlasTest, RasterisesOnceAndReusesTheEntry) {
  const std::unique_ptr<FontFace> face = *FontFace::Create(EmbeddedFontData());
  GlyphAtlas atlas(256);
  const ShapedText shaped = Shaper().Shape("H", TextDirection::kLeftToRight);
  const auto first = atlas.Lookup(*face, shaped.glyphs.front().glyph, 16.0F);
  ASSERT_TRUE(first.ok());
  EXPECT_GT(first->width, 0);
  EXPECT_TRUE(atlas.Dirty());
  atlas.ClearDirty();
  const auto second = atlas.Lookup(*face, shaped.glyphs.front().glyph, 16.0F);
  ASSERT_TRUE(second.ok());
  EXPECT_EQ(first->u0, second->u0);
  EXPECT_FALSE(atlas.Dirty());
  EXPECT_EQ(atlas.GlyphCount(), 1U);
  const auto larger = atlas.Lookup(*face, shaped.glyphs.front().glyph, 32.0F);
  ASSERT_TRUE(larger.ok());
  EXPECT_GT(larger->width, first->width);
}

TEST(FontFaceTest, SyntheticBoldThickensAndSyntheticItalicShearsTheGlyph) {
  const std::unique_ptr<FontFace> face = *FontFace::Create(EmbeddedFontData());
  const std::uint32_t glyph =
      Shaper().Shape("H", TextDirection::kLeftToRight).glyphs.front().glyph;
  const auto ink = [](const GlyphBitmap& bitmap) {
    std::uint64_t total = 0;
    for (const std::uint8_t value : bitmap.pixels) {
      total += value;
    }
    return total;
  };
  const auto regular = face->Rasterise(glyph, 40.0F);
  const auto bold = face->Rasterise(glyph, 40.0F, GlyphStyle{.bold = true});
  const auto italic = face->Rasterise(glyph, 40.0F, GlyphStyle{.italic = true});
  ASSERT_TRUE(regular.has_value());
  ASSERT_TRUE(bold.has_value());
  ASSERT_TRUE(italic.has_value());
  EXPECT_GT(ink(*bold), ink(*regular) + (ink(*regular) / 10));
  EXPECT_GE(bold->width, regular->width);
  EXPECT_GT(italic->width, regular->width);
  EXPECT_EQ(italic->height, regular->height);
  const auto top_centre = [](const GlyphBitmap& bitmap) {
    std::uint64_t weighted = 0;
    std::uint64_t total = 0;
    for (int column = 0; column < bitmap.width; ++column) {
      const auto value = bitmap.pixels.at(static_cast<std::size_t>(column));
      weighted += static_cast<std::uint64_t>(value) *
                  static_cast<std::uint64_t>(bitmap.left + column);
      total += value;
    }
    return static_cast<double>(weighted) / static_cast<double>(total);
  };
  const auto bottom_centre = [](const GlyphBitmap& bitmap) {
    const auto row = static_cast<std::size_t>(bitmap.height - 1) *
                     static_cast<std::size_t>(bitmap.width);
    std::uint64_t weighted = 0;
    std::uint64_t total = 0;
    for (int column = 0; column < bitmap.width; ++column) {
      const auto value =
          bitmap.pixels.at(row + static_cast<std::size_t>(column));
      weighted += static_cast<std::uint64_t>(value) *
                  static_cast<std::uint64_t>(bitmap.left + column);
      total += value;
    }
    return static_cast<double>(weighted) / static_cast<double>(total);
  };
  EXPECT_GT(top_centre(*italic) - bottom_centre(*italic),
            top_centre(*regular) - bottom_centre(*regular) + 3.0);
  const auto both =
      face->Rasterise(glyph, 40.0F, GlyphStyle{.bold = true, .italic = true});
  ASSERT_TRUE(both.has_value());
  EXPECT_GT(both->width, bold->width);
}

TEST(FontFaceTest, SidewaysGlyphsTurnAQuarterClockwise) {
  const std::unique_ptr<FontFace> face = *FontFace::Create(EmbeddedFontData());
  const std::uint32_t glyph =
      Shaper().Shape("L", TextDirection::kLeftToRight).glyphs.front().glyph;
  const auto upright = face->Rasterise(glyph, 60.0F);
  const auto turned =
      face->Rasterise(glyph, 60.0F, GlyphStyle{.sideways = true});
  ASSERT_TRUE(upright.has_value());
  ASSERT_TRUE(turned.has_value());
  EXPECT_NEAR(turned->width, upright->height, 1);
  EXPECT_NEAR(turned->height, upright->width, 1);
  const auto row_ink = [](const GlyphBitmap& bitmap, int row) {
    std::uint64_t total = 0;
    std::uint64_t weighted = 0;
    for (int column = 0; column < bitmap.width; ++column) {
      const auto value =
          bitmap.pixels.at((static_cast<std::size_t>(row) *
                            static_cast<std::size_t>(bitmap.width)) +
                           static_cast<std::size_t>(column));
      total += value;
      weighted += static_cast<std::uint64_t>(value) *
                  static_cast<std::uint64_t>(column);
    }
    return std::pair{total, total == 0 ? 0.0
                                       : static_cast<double>(weighted) /
                                             static_cast<double>(total)};
  };
  const auto top = row_ink(*turned, 0);
  const auto bottom = row_ink(*turned, turned->height - 1);
  EXPECT_GT(top.first, 2 * bottom.first);
  EXPECT_LT(bottom.second, top.second - 5.0);
}

TEST(GlyphAtlasTest, CachesEachSyntheticStyleSeparately) {
  const std::unique_ptr<FontFace> face = *FontFace::Create(EmbeddedFontData());
  GlyphAtlas atlas(256);
  const std::uint32_t glyph =
      Shaper().Shape("H", TextDirection::kLeftToRight).glyphs.front().glyph;
  const auto regular = atlas.Lookup(*face, glyph, 16.0F);
  const auto bold = atlas.Lookup(*face, glyph, 16.0F, 0, {.bold = true});
  const auto italic = atlas.Lookup(*face, glyph, 16.0F, 0, {.italic = true});
  const auto sideways =
      atlas.Lookup(*face, glyph, 16.0F, 0, {.sideways = true});
  ASSERT_TRUE(regular.ok());
  ASSERT_TRUE(sideways.ok());
  EXPECT_NE(sideways->u0, regular->u0);
  ASSERT_TRUE(bold.ok());
  ASSERT_TRUE(italic.ok());
  EXPECT_EQ(atlas.GlyphCount(), 4U);
  EXPECT_NE(regular->u0, bold->u0);
  EXPECT_NE(bold->u0, italic->u0);
  const auto again = atlas.Lookup(*face, glyph, 16.0F, 0, {.bold = true});
  ASSERT_TRUE(again.ok());
  EXPECT_EQ(again->u0, bold->u0);
  EXPECT_EQ(atlas.GlyphCount(), 4U);
}

TEST(GlyphAtlasTest, ReportsFullnessAndRecoversAfterReset) {
  const std::unique_ptr<FontFace> face = *FontFace::Create(EmbeddedFontData());
  GlyphAtlas atlas(32);
  const ShapedText shaped = Shaper().Shape("HW", TextDirection::kLeftToRight);
  EXPECT_TRUE(atlas.Lookup(*face, shaped.glyphs.at(0).glyph, 20.0F).ok());
  EXPECT_FALSE(atlas.Lookup(*face, shaped.glyphs.at(1).glyph, 28.0F).ok());
  atlas.Reset();
  EXPECT_EQ(atlas.GlyphCount(), 0U);
  EXPECT_TRUE(atlas.Lookup(*face, shaped.glyphs.at(1).glyph, 20.0F).ok());
}

TEST(GlyphAtlasTest, RejectsInvalidSizesBeforeQuantisingOrRasterising) {
  const auto face = FontFace::Create(EmbeddedFontData());
  ASSERT_TRUE(face.ok());
  GlyphAtlas atlas(32);
  for (const float size : {0.0F, -1.0F, std::numeric_limits<float>::infinity(),
                           std::numeric_limits<float>::quiet_NaN(),
                           std::numeric_limits<float>::max()}) {
    EXPECT_FALSE((*face)->Rasterise(0, size));
    EXPECT_TRUE(
        absl::IsInvalidArgument(atlas.Lookup(**face, 0, size).status()));
  }
  EXPECT_EQ(atlas.GlyphCount(), 0U);
}

TEST(IconTest, MapsTokensAndFallsBackToADot) {
  EXPECT_EQ(IconFromToken("icon.play"), IconId::kPlay);
  EXPECT_EQ(IconFromToken("icon.volume_off"), IconId::kVolumeOff);
  EXPECT_EQ(IconFromToken("icon.volume"), IconId::kVolumeOn);
  EXPECT_EQ(IconFromToken("icon.seek"), IconId::kSeek);
  EXPECT_EQ(IconFromToken("icon.pip"), IconId::kPip);
  EXPECT_EQ(IconFromToken("icon.captions"), IconId::kCaptions);
  EXPECT_EQ(IconFromToken("icon.spinner"), IconId::kSpinner);
  EXPECT_EQ(IconFromToken("icon.error"), IconId::kError);
  EXPECT_EQ(IconFromToken("icon.something_custom"), IconId::kDot);
}

class IconAtlasTest : public ::testing::Test {
 protected:
  static IconSet Defaults() {
    absl::StatusOr<std::shared_ptr<const IconSet>> icons = DefaultIconSet();
    EXPECT_TRUE(icons.ok());
    return icons.ok() ? IconSet(**icons) : IconSet();
  }

  static std::uint8_t At(const IconCoverageAtlas& atlas, IconId icon,
                         double unit_x, double unit_y) {
    const IconAtlasRegion region = atlas.CellRegion(icon);
    const int scale = atlas.PixelsPerUnit();
    const int x = region.x + kIconCellPadding +
                  static_cast<int>(unit_x * static_cast<double>(scale));
    const int y = region.y + kIconCellPadding +
                  static_cast<int>(unit_y * static_cast<double>(scale));
    return atlas.Pixels().at((static_cast<std::size_t>(y) *
                              static_cast<std::size_t>(atlas.Width())) +
                             static_cast<std::size_t>(x));
  }
};

TEST_F(IconAtlasTest, EveryIconHasNamedCoverageAtItsCentreAndNoneInItsPadding) {
  for (const int scale : {2, 4, 6}) {
    const absl::StatusOr<IconCoverageAtlas> atlas =
        IconCoverageAtlas::Create(Defaults(), scale);
    ASSERT_TRUE(atlas.ok()) << atlas.status();
    for (std::size_t index = 0; index < kIconCount; ++index) {
      const auto icon = static_cast<IconId>(index);
      EXPECT_FALSE(IconName(icon).empty()) << index;
      const IconAtlasRegion region = atlas->CellRegion(icon);
      std::uint8_t maximum = 0;
      std::uint8_t minimum = 255;
      for (int row = 0; row < region.height; ++row) {
        for (int column = 0; column < region.width; ++column) {
          const std::uint8_t value =
              atlas->Pixels().at((static_cast<std::size_t>(region.y + row) *
                                  static_cast<std::size_t>(atlas->Width())) +
                                 static_cast<std::size_t>(region.x + column));
          maximum = std::max(maximum, value);
          minimum = std::min(minimum, value);
          const bool padding = row < kIconCellPadding ||
                               column < kIconCellPadding ||
                               row >= region.height - kIconCellPadding ||
                               column >= region.width - kIconCellPadding;
          if (padding) {
            EXPECT_EQ(value, 0) << index;
          }
        }
      }
      EXPECT_EQ(maximum, 255) << index << " at " << scale;
      EXPECT_EQ(minimum, 0) << index << " at " << scale;
    }
    EXPECT_FALSE(atlas->DirtyRegion().has_value());
  }
}

TEST_F(IconAtlasTest, CellsTileTheAtlasWithoutOverlap) {
  const absl::StatusOr<IconCoverageAtlas> atlas =
      IconCoverageAtlas::Create(Defaults(), 2);
  ASSERT_TRUE(atlas.ok());
  EXPECT_EQ(atlas->CellSize(), (kIconGridUnits * 2) + (2 * kIconCellPadding));
  EXPECT_EQ(atlas->Width(), kIconCellsPerRow * atlas->CellSize());
  EXPECT_EQ(atlas->Height() % atlas->CellSize(), 0);
  EXPECT_EQ(atlas->Pixels().size(),
            static_cast<std::size_t>(atlas->Width()) *
                static_cast<std::size_t>(atlas->Height()));
  for (std::size_t index = 0; index < kIconCount; ++index) {
    const IconAtlasCell cell = atlas->Cell(static_cast<IconId>(index));
    const IconAtlasRegion region =
        atlas->CellRegion(static_cast<IconId>(index));
    EXPECT_FLOAT_EQ(cell.u0 * static_cast<float>(atlas->Width()),
                    static_cast<float>(region.x));
    EXPECT_FLOAT_EQ(cell.v1 * static_cast<float>(atlas->Height()),
                    static_cast<float>(region.y + region.height));
  }
  const auto glyph = static_cast<float>(kIconGridUnits * 2);
  EXPECT_FLOAT_EQ(atlas->CellScale(),
                  static_cast<float>(atlas->CellSize()) / glyph);
}

TEST_F(IconAtlasTest, ThePlayTriangleIsFilledAndAntiAliasedOnItsEdge) {
  const absl::StatusOr<IconCoverageAtlas> atlas =
      IconCoverageAtlas::Create(Defaults(), 4);
  ASSERT_TRUE(atlas.ok());
  EXPECT_EQ(At(*atlas, IconId::kPlay, 10.0, 12.0), 255);
  EXPECT_EQ(At(*atlas, IconId::kPlay, 21.5, 12.0), 0);
  EXPECT_EQ(At(*atlas, IconId::kPlay, 2.0, 2.0), 0);
  bool partial = false;
  for (const std::uint8_t value : atlas->Pixels()) {
    partial = partial || (value > 0 && value < 255);
  }
  EXPECT_TRUE(partial);
}

TEST_F(IconAtlasTest, PixelsPerUnitFollowsTheDensityAndIsBounded) {
  EXPECT_EQ(IconPixelsPerUnit(1.0F), kIconSupersample);
  EXPECT_EQ(IconPixelsPerUnit(1.25F), 2 * kIconSupersample);
  EXPECT_EQ(IconPixelsPerUnit(2.0F), 2 * kIconSupersample);
  EXPECT_EQ(IconPixelsPerUnit(3.0F), 3 * kIconSupersample);
  EXPECT_EQ(IconPixelsPerUnit(0.0F), kIconSupersample);
  EXPECT_EQ(IconPixelsPerUnit(-4.0F), kIconSupersample);
  EXPECT_EQ(IconPixelsPerUnit(100.0F), kIconMaxDensity * kIconSupersample);
  EXPECT_EQ(IconPixelsPerUnit(std::numeric_limits<float>::quiet_NaN()),
            kIconSupersample);
  EXPECT_EQ(IconPixelsPerUnit(std::numeric_limits<float>::infinity()),
            kIconSupersample);
}

TEST_F(IconAtlasTest, RejectsBadScalesAndIncompleteThemes) {
  EXPECT_FALSE(IconCoverageAtlas::Create(Defaults(), 0).ok());
  EXPECT_FALSE(IconCoverageAtlas::Create(Defaults(), 1000).ok());
  IconSet incomplete = Defaults();
  incomplete.erase("play");
  const absl::StatusOr<IconCoverageAtlas> atlas =
      IconCoverageAtlas::Create(incomplete, 2);
  ASSERT_FALSE(atlas.ok());
  EXPECT_TRUE(absl::IsNotFound(atlas.status()));
}

TEST_F(IconAtlasTest, ACurvedStrokedDashedGradientClippedIconIsDrawn) {
  const absl::StatusOr<umbra::theme::SvgIcon> icon = umbra::theme::ReadSvgIcon(
      "<svg viewBox=\"0 0 24 24\"><defs>"
      "<clipPath id=\"c\"><path d=\"M 0 0 L 24 0 L 24 12 L 0 12 Z\"/>"
      "</clipPath>"
      "<linearGradient id=\"g\"><stop offset=\"0\" "
      "stop-opacity=\"1\"/><stop offset=\"1\" stop-opacity=\"1\"/>"
      "</linearGradient></defs>"
      "<g clip-path=\"url(#c)\"><path d=\"M 12 2 C 18 2 22 6 22 12 "
      "C 22 18 18 22 12 22 C 6 22 2 18 2 12 C 2 6 6 2 12 2 Z\" "
      "fill=\"none\" stroke=\"url(#g)\" stroke-width=\"3\" "
      "stroke-dasharray=\"4 2\"/></g></svg>");
  ASSERT_TRUE(icon.ok()) << icon.status();
  IconSet icons = Defaults();
  icons.insert_or_assign("play", *icon);
  const absl::StatusOr<IconCoverageAtlas> atlas =
      IconCoverageAtlas::Create(icons, 4);
  ASSERT_TRUE(atlas.ok()) << atlas.status();
  const IconAtlasRegion region = atlas->CellRegion(IconId::kPlay);
  const int middle =
      region.y + kIconCellPadding + (12 * atlas->PixelsPerUnit());
  std::size_t top = 0;
  std::size_t bottom = 0;
  std::size_t partial = 0;
  for (int row = region.y; row < region.y + region.height; ++row) {
    for (int column = region.x; column < region.x + region.width; ++column) {
      const std::uint8_t value =
          atlas->Pixels().at((static_cast<std::size_t>(row) *
                              static_cast<std::size_t>(atlas->Width())) +
                             static_cast<std::size_t>(column));
      (row < middle ? top : bottom) += value > 0 ? 1 : 0;
      partial += value > 0 && value < 255 ? 1 : 0;
    }
  }
  EXPECT_GT(top, 100U);
  EXPECT_EQ(bottom, 0U);
  EXPECT_GT(partial, 0U);
  EXPECT_EQ(At(*atlas, IconId::kPlay, 12.0, 12.0), 0);
}

TEST_F(IconAtlasTest, RedrawReplacesOneCellAndReportsOnlyThatRegion) {
  absl::StatusOr<IconCoverageAtlas> atlas =
      IconCoverageAtlas::Create(Defaults(), 2);
  ASSERT_TRUE(atlas.ok());
  const std::vector<std::uint8_t> before = atlas->Pixels();
  const absl::StatusOr<umbra::theme::SvgIcon> square =
      umbra::theme::ReadSvgIcon(
          "<svg viewBox=\"0 0 24 24\"><path d=\"M 0 0 L 24 0 L 24 24 L 0 24 "
          "Z\"/></svg>");
  ASSERT_TRUE(square.ok());
  ASSERT_TRUE(atlas->Redraw(IconId::kPause, *square).ok());
  ASSERT_TRUE(atlas->DirtyRegion().has_value());
  EXPECT_EQ(*atlas->DirtyRegion(), atlas->CellRegion(IconId::kPause));
  EXPECT_EQ(At(*atlas, IconId::kPause, 0.5, 0.5), 255);
  const IconAtlasRegion region = atlas->CellRegion(IconId::kPause);
  for (std::size_t offset = 0; offset < before.size(); ++offset) {
    const auto x =
        static_cast<int>(offset % static_cast<std::size_t>(atlas->Width()));
    const auto y =
        static_cast<int>(offset / static_cast<std::size_t>(atlas->Width()));
    const bool inside = x >= region.x && x < region.x + region.width &&
                        y >= region.y && y < region.y + region.height;
    if (!inside) {
      ASSERT_EQ(atlas->Pixels()[offset], before[offset]) << offset;
    }
  }
  ASSERT_TRUE(atlas->Redraw(IconId::kPlay, *square).ok());
  const IconAtlasRegion merged = *atlas->DirtyRegion();
  EXPECT_LE(merged.x, atlas->CellRegion(IconId::kPlay).x);
  EXPECT_GE(merged.x + merged.width,
            atlas->CellRegion(IconId::kPause).x + atlas->CellSize());
  atlas->ClearDirty();
  EXPECT_FALSE(atlas->DirtyRegion().has_value());
  EXPECT_FALSE(atlas->Redraw(static_cast<IconId>(kIconCount), *square).ok());
}

TEST(StringsTest, SelectorsAcceptWhitespaceAfterTheLastBranch) {
  const std::vector<umbra::ui::TextArg> args = {
      umbra::ui::TextArg{.name = "seconds", .value = std::int64_t{2}}};
  EXPECT_EQ(
      FormatPattern("{seconds, plural, one {# second} other {# seconds} }",
                    args, Locale::kEnglish),
      "2 seconds");
  EXPECT_EQ(
      FormatPattern("{seconds, plural,\n one {# second}\n other {# seconds}\n}",
                    args, Locale::kEnglish),
      "2 seconds");
  EXPECT_EQ(
      FormatPattern(
          "{seconds, plural, one {# second} other {# seconds} \t\n}",
          {umbra::ui::TextArg{.name = "seconds", .value = std::int64_t{1}}},
          Locale::kEnglish),
      "1 second");
  EXPECT_EQ(FormatPattern("{seconds, plural, one {# секунду} few {# секунды} "
                          "many {# секунд} other {# секунды} }",
                          args, Locale::kRussian),
            "2 секунды");
}

TEST(ClockTextTest, LiveStreamsShowTheDistanceBehindTheEdgeOnly) {
  const StringCatalogue english;
  umbra::ui::SeekBarSection seek_bar;
  seek_bar.live = true;
  seek_bar.window_start_us = 0;
  seek_bar.window_end_us = 600'000'000;
  seek_bar.at_live_edge = false;
  EXPECT_EQ(ClockText(seek_bar, 558'000'000, english, false), "-0:42");
  EXPECT_EQ(ClockText(seek_bar, 600'000'000, english, false), "-0:00");
  EXPECT_EQ(ClockText(seek_bar, 700'000'000, english, false), "-0:00");
  seek_bar.window_end_us = 4'000'000'000;
  EXPECT_EQ(ClockText(seek_bar, 0, english, false), "-1:06:40");
  seek_bar.at_live_edge = true;
  EXPECT_EQ(ClockText(seek_bar, 3'999'000'000, english, false), "");
}

TEST(ClockTextTest, LiveReservationUsesTheWholeWindowWithZeroedDigits) {
  const StringCatalogue english;
  umbra::ui::SeekBarSection seek_bar;
  seek_bar.live = true;
  seek_bar.window_start_us = 100'000'000;
  seek_bar.window_end_us = 760'000'000;
  seek_bar.at_live_edge = true;
  EXPECT_EQ(ClockText(seek_bar, 0, english, true), "-00:00");
  seek_bar.window_end_us = 4'000'000'000;
  EXPECT_EQ(ClockText(seek_bar, 0, english, true), "-0:00:00");
}

TEST(StringsTest, FormatsClocksAndPlaceholders) {
  EXPECT_EQ(FormatClock(0, false), "0:00");
  EXPECT_EQ(FormatClock(75'000'000, false), "1:15");
  EXPECT_EQ(FormatClock(3'725'000'000, false), "1:02:05");
  const StringCatalogue english;
  EXPECT_EQ(
      english.Resolve(
          "error.message",
          {umbra::ui::TextArg{.name = "category",
                              .value = std::string("network")},
           umbra::ui::TextArg{.name = "code", .value = std::int64_t{1001}}}),
      "Network error 1001.");
  EXPECT_EQ(english.Resolve("error.message",
                            {umbra::ui::TextArg{.name = "category",
                                                .value = std::string("decode")},
                             umbra::ui::TextArg{.name = "code",
                                                .value = std::int64_t{4001}}}),
            "Decoder error 4001.");
  EXPECT_EQ(
      english.Resolve(
          "value.time_of_total",
          {umbra::ui::TextArg{.name = "elapsed_s", .value = std::int64_t{1}},
           umbra::ui::TextArg{.name = "total_s", .value = std::int64_t{2}}}),
      "1 second of 2 seconds");
  EXPECT_EQ(
      english.Resolve(
          "value.time_of_total",
          {umbra::ui::TextArg{.name = "elapsed_s", .value = std::int64_t{65}},
           umbra::ui::TextArg{.name = "total_s", .value = std::int64_t{3600}}}),
      "65 seconds of 3600 seconds");
  EXPECT_EQ(
      english.Resolve(
          "value.time_of_total",
          {umbra::ui::TextArg{.name = "elapsed_s", .value = std::int64_t{-1}},
           umbra::ui::TextArg{.name = "total_s", .value = std::int64_t{2}}}),
      "-1 second of 2 seconds");
  EXPECT_EQ(english.Resolve("announce.seeked",
                            {umbra::ui::TextArg{.name = "position_s",
                                                .value = std::int64_t{1}}}),
            "Playback position changed to 1 second");
  EXPECT_EQ(english.Resolve("announce.error",
                            {umbra::ui::TextArg{.name = "code",
                                                .value = std::int64_t{1001}}}),
            "Playback error 1001");
  EXPECT_EQ(
      StringCatalogue(Locale::kPseudoAccented)
          .Resolve(
              "ad.pod_position",
              {umbra::ui::TextArg{.name = "index", .value = std::int64_t{2}},
               umbra::ui::TextArg{.name = "count", .value = std::int64_t{3}}}),
      "[Ád 2 óf 3 ~~~]");
  EXPECT_EQ(
      StringCatalogue(Locale::kPseudoMirrored)
          .Resolve(
              "ad.pod_position",
              {umbra::ui::TextArg{.name = "index", .value = std::int64_t{2}},
               umbra::ui::TextArg{.name = "count", .value = std::int64_t{3}}}),
      "[Ad 2 of 3]");
  EXPECT_EQ(english.Resolve("value.live",
                            {umbra::ui::TextArg{.name = "behind_s",
                                                .value = std::int64_t{1}}}),
            "Live, 1 second behind");
  EXPECT_EQ(english.Resolve("value.live",
                            {umbra::ui::TextArg{.name = "behind_s",
                                                .value = std::int64_t{101}}}),
            "Live, 101 seconds behind");
  EXPECT_EQ(english.Resolve("value.live",
                            {umbra::ui::TextArg{
                                .name = "behind_s",
                                .value = std::int64_t{9'007'199'254'740'993}}}),
            "Live, 9007199254740993 seconds behind");
  const StringCatalogue russian(Locale::kRussian);
  EXPECT_EQ(russian.Resolve("value.live",
                            {umbra::ui::TextArg{.name = "behind_s",
                                                .value = std::int64_t{5}}}),
            "Прямой эфир, отставание на 5 секунд");
  EXPECT_EQ(
      russian.Resolve(
          "value.time_of_total",
          {umbra::ui::TextArg{.name = "elapsed_s", .value = std::int64_t{1}},
           umbra::ui::TextArg{.name = "total_s", .value = std::int64_t{2}}}),
      "1 секунда из 2 секунд");
  EXPECT_EQ(
      russian.Resolve(
          "value.time_of_total",
          {umbra::ui::TextArg{.name = "elapsed_s", .value = std::int64_t{3}},
           umbra::ui::TextArg{.name = "total_s", .value = std::int64_t{5}}}),
      "3 секунды из 5 секунд");
  EXPECT_EQ(
      russian.Resolve(
          "value.time_of_total",
          {umbra::ui::TextArg{.name = "elapsed_s", .value = std::int64_t{11}},
           umbra::ui::TextArg{.name = "total_s", .value = std::int64_t{21}}}),
      "11 секунд из 21 секунды");
  EXPECT_EQ(
      russian.Resolve(
          "value.time_of_total",
          {umbra::ui::TextArg{.name = "elapsed_s", .value = std::int64_t{-2}},
           umbra::ui::TextArg{.name = "total_s", .value = std::int64_t{2}}}),
      "-2 секунды из 2 секунд");
  EXPECT_EQ(
      russian.Resolve(
          "value.time_of_total",
          {umbra::ui::TextArg{.name = "elapsed_s", .value = std::int64_t{-5}},
           umbra::ui::TextArg{.name = "total_s", .value = std::int64_t{2}}}),
      "-5 секунд из 2 секунд");
  EXPECT_EQ(russian.Resolve("announce.seeked",
                            {umbra::ui::TextArg{.name = "position_s",
                                                .value = std::int64_t{5}}}),
            "Позиция воспроизведения изменена на 5 секунд");
  const std::vector<std::pair<std::int64_t, std::string>> russian_forms{
      {0, "0 секунд из 1 секунды"},    {2, "2 секунды из 1 секунды"},
      {4, "4 секунды из 1 секунды"},   {5, "5 секунд из 1 секунды"},
      {14, "14 секунд из 1 секунды"},  {21, "21 секунда из 1 секунды"},
      {22, "22 секунды из 1 секунды"}, {25, "25 секунд из 1 секунды"},
  };
  for (const auto& [elapsed, expected] : russian_forms) {
    EXPECT_EQ(
        russian.Resolve(
            "value.time_of_total",
            {umbra::ui::TextArg{.name = "elapsed_s", .value = elapsed},
             umbra::ui::TextArg{.name = "total_s", .value = std::int64_t{1}}}),
        expected);
  }
  EXPECT_EQ(
      russian.Resolve(
          "value.time_of_total",
          {umbra::ui::TextArg{.name = "elapsed_s", .value = 1.5},
           umbra::ui::TextArg{.name = "total_s", .value = std::int64_t{1}}}),
      "1.5 секунды из 1 секунды");
}

TEST(InputTranslatorTest, LetterKeysUseSharedLowercaseBindings) {
  EXPECT_EQ(KeyName(SDLK_M, SDL_KMOD_NONE), "m");
  EXPECT_EQ(KeyName(SDLK_SPACE, SDL_KMOD_NONE), "Space");
  EXPECT_TRUE(
      umbra::ui::KeyToIntent(*KeyName(SDLK_M, SDL_KMOD_NONE)).has_value());
}

TEST(InputTranslatorTest, SeeksOnlyForAnEnabledDoubleClickOnTheVideo) {
  Layout layout;
  layout.viewport = Size{640.0F, 360.0F};
  const auto check = [&](const std::vector<std::string>& devices,
                         SDL_MouseID device, float first, float second,
                         int expected_steps) {
    InputTranslator translator;
    SDL_Event event{};
    event.button.button = SDL_BUTTON_LEFT;
    event.button.which = device;
    event.button.y = 30.0F;
    const auto click = [&](float x, std::uint8_t count) {
      event.button.x = x;
      event.button.clicks = count;
      event.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
      static_cast<void>(
          translator.Translate(event, layout, true, false, devices));
      return Release(translator, event, layout, true, devices);
    };
    const auto initial = click(first, 1);
    const auto result = click(second, 2);
    ASSERT_EQ(initial.size(), 1U);
    ASSERT_EQ(result.size(), 1U);
    const auto& intent = std::get<umbra::ui::Intent>(result.front());
    if (expected_steps == 0) {
      EXPECT_FALSE(std::holds_alternative<umbra::ui::SeekSteps>(intent));
    } else {
      const auto* seek = std::get_if<umbra::ui::SeekSteps>(&intent);
      ASSERT_NE(seek, nullptr);
      EXPECT_EQ(seek->steps, expected_steps);
    }
  };
  check({"touch"}, SDL_TOUCH_MOUSEID, 30.0F, 30.0F, -1);
  check({"touch"}, 1U, 30.0F, 30.0F, 0);
  check({"desktop"}, 1U, 480.0F, 480.0F, 1);
  check({"desktop"}, 1U, 319.0F, 321.0F, 0);
  check({}, SDL_TOUCH_MOUSEID, 30.0F, 30.0F, 0);
}

TEST(InputTranslatorTest, SeeksForEveryPairInARunOfTaps) {
  Layout layout;
  layout.viewport = Size{640.0F, 360.0F};
  const std::vector<std::string> devices{"touch"};
  InputTranslator translator;
  SDL_Event event{};
  event.button.button = SDL_BUTTON_LEFT;
  event.button.which = SDL_TOUCH_MOUSEID;
  event.button.x = 480.0F;
  event.button.y = 30.0F;
  std::vector<bool> sought;
  for (std::uint8_t count = 1; count <= 4; ++count) {
    event.button.clicks = count;
    event.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    static_cast<void>(
        translator.Translate(event, layout, true, false, devices));
    const auto released = Release(translator, event, layout, true, devices);
    sought.push_back(Contains<umbra::ui::SeekSteps>(released));
  }
  EXPECT_EQ(sought, (std::vector<bool>{false, true, false, true}));
}

TEST(InputTranslatorTest, TouchMotionDoesNotRevealControlsBeforeThePress) {
  Layout layout;
  layout.viewport = Size{640.0F, 360.0F};
  InputTranslator translator;
  SDL_Event event{};
  event.type = SDL_EVENT_MOUSE_MOTION;
  event.motion.which = SDL_TOUCH_MOUSEID;
  event.motion.x = 30.0F;
  event.motion.y = 30.0F;
  const auto touched = translator.Translate(event, layout, false, false, {});
  EXPECT_TRUE(touched.empty());
  event.motion.which = 0;
  const auto moved = translator.Translate(event, layout, false, false, {});
  ASSERT_EQ(moved.size(), 1U);
  const auto* intent = std::get_if<umbra::ui::Intent>(&moved.front());
  ASSERT_NE(intent, nullptr);
  EXPECT_TRUE(std::holds_alternative<umbra::ui::PointerActivity>(*intent));
}

TEST(InputTranslatorTest, SurfacePressKeepsHiddenControlsShown) {
  Layout layout;
  layout.viewport = Size{640.0F, 360.0F};
  const std::vector<std::string> devices{"touch"};
  const auto tap = [&](bool chrome_visible) {
    InputTranslator translator;
    SDL_Event event{};
    event.button.button = SDL_BUTTON_LEFT;
    event.button.which = SDL_TOUCH_MOUSEID;
    event.button.x = 30.0F;
    event.button.y = 30.0F;
    event.button.clicks = 1;
    event.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    auto inputs =
        translator.Translate(event, layout, chrome_visible, false, devices);
    auto released = Release(translator, event, layout, chrome_visible, devices);
    inputs.insert(inputs.end(), released.begin(), released.end());
    return Contains<umbra::ui::ToggleControls>(inputs);
  };
  EXPECT_FALSE(tap(false));
  EXPECT_TRUE(tap(true));
}

TEST(InputTranslatorTest, CancelledTouchDoesNotCompleteADoubleTap) {
  Layout layout;
  layout.viewport = Size{640.0F, 360.0F};
  const std::vector<std::string> devices{"touch"};
  InputTranslator translator;
  SDL_Event event{};
  event.button.button = SDL_BUTTON_LEFT;
  event.button.which = SDL_TOUCH_MOUSEID;
  event.button.x = 480.0F;
  event.button.y = 30.0F;
  const auto touch = [&](std::uint8_t count, SDL_EventType end) {
    event.button.clicks = count;
    event.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    static_cast<void>(
        translator.Translate(event, layout, true, false, devices));
    event.type = SDL_EVENT_MOUSE_BUTTON_UP;
    EXPECT_TRUE(
        translator.Translate(event, layout, true, false, devices).empty());
    event.type = end;
    return translator.Translate(event, layout, true, false, devices);
  };
  EXPECT_TRUE(
      Contains<umbra::ui::ToggleControls>(touch(1, SDL_EVENT_FINGER_UP)));
  EXPECT_TRUE(touch(2, SDL_EVENT_FINGER_CANCELED).empty());
  EXPECT_FALSE(Contains<umbra::ui::SeekSteps>(touch(3, SDL_EVENT_FINGER_UP)));
  EXPECT_TRUE(Contains<umbra::ui::SeekSteps>(touch(4, SDL_EVENT_FINGER_UP)));
}

TEST(InputTranslatorTest, CancelledTouchDoesNotActivateAControlOrSeek) {
  Layout layout;
  layout.viewport = Size{640.0F, 360.0F};
  ControlLayout play;
  play.id = umbra::ui::ControlId::kPlayPause;
  play.hit = Rect{0.0F, 300.0F, 40.0F, 40.0F};
  ControlLayout seek_bar;
  seek_bar.id = umbra::ui::ControlId::kSeekBar;
  seek_bar.hit = Rect{100.0F, 300.0F, 200.0F, 40.0F};
  seek_bar.track = Rect{100.0F, 318.0F, 200.0F, 4.0F};
  seek_bar.slider = true;
  layout.controls = {play, seek_bar};
  const auto cancel = [&](float x) {
    InputTranslator translator;
    SDL_Event event{};
    event.button.button = SDL_BUTTON_LEFT;
    event.button.which = SDL_TOUCH_MOUSEID;
    event.button.x = x;
    event.button.y = 320.0F;
    event.button.clicks = 1;
    event.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    static_cast<void>(translator.Translate(event, layout, true));
    event.type = SDL_EVENT_MOUSE_BUTTON_UP;
    EXPECT_TRUE(translator.Translate(event, layout, true).empty());
    event.type = SDL_EVENT_FINGER_CANCELED;
    auto inputs = translator.Translate(event, layout, true);
    EXPECT_FALSE(translator.Dragging());
    EXPECT_EQ(translator.GetInteraction().pressed, std::nullopt);
    event.type = SDL_EVENT_FINGER_UP;
    EXPECT_TRUE(translator.Translate(event, layout, true).empty());
    return inputs;
  };
  EXPECT_TRUE(cancel(20.0F).empty());
  const auto scrubbed = cancel(200.0F);
  EXPECT_TRUE(Contains<umbra::ui::ScrubCancel>(scrubbed));
  EXPECT_FALSE(Contains<umbra::ui::ScrubEnd>(scrubbed));
}

TEST(StringsTest, PseudoLocalesAccentAndExpandButKeepPlaceholders) {
  const std::string accented = PseudoAccent("Error {code}");
  EXPECT_EQ(accented.front(), '[');
  EXPECT_NE(accented.find("{code}"), std::string::npos);
  EXPECT_NE(accented.find("\xC3\x89"), std::string::npos);
  EXPECT_GT(accented.size(), std::string("Error {code}").size());
  const StringCatalogue mirrored(Locale::kPseudoMirrored);
  EXPECT_EQ(mirrored.Direction(), TextDirection::kRightToLeft);
  EXPECT_EQ(StringCatalogue(Locale::kPseudoAccented).Direction(),
            TextDirection::kLeftToRight);
}

TEST(AnimationTest, EasingStartsAtZeroEndsAtOneAndIsMonotonic) {
  const CubicBezier curve{.x1 = 0.2, .y1 = 0.0, .x2 = 0.0, .y2 = 1.0};
  EXPECT_NEAR(EvaluateEasing(curve, 0.0F), 0.0F, 1e-3);
  EXPECT_NEAR(EvaluateEasing(curve, 1.0F), 1.0F, 1e-3);
  float previous = 0;
  for (int step = 1; step <= 10; ++step) {
    const float value = EvaluateEasing(curve, static_cast<float>(step) / 10);
    EXPECT_GE(value, previous);
    previous = value;
  }
}

TEST(StyleTest, AWidePaletteIsReadAsExtendedSrgb) {
  umbra::theme::Selection selection;
  selection.token_overrides["player.seekbar.played"] =
      R"({"colorSpace":"display-p3","components":[1,0.5,0]})";
  const Style srgb = testing::ThemeStyle(selection);
  for (const float channel :
       {srgb.played.red, srgb.played.green, srgb.played.blue}) {
    EXPECT_GE(channel, 0.0F);
    EXPECT_LE(channel, 1.0F);
  }
  selection.palette = umbra::theme::Palette::kDisplayP3;
  const Style wide = testing::ThemeStyle(selection);
  const umbra::theme::Rgba expected = umbra::theme::ToExtendedSrgb(
      umbra::theme::Rgba{.red = 1, .green = 0.5, .blue = 0, .alpha = 1},
      umbra::theme::Palette::kDisplayP3);
  EXPECT_NEAR(wide.played.red, expected.red, 1e-4);
  EXPECT_NEAR(wide.played.green, expected.green, 1e-4);
  EXPECT_NEAR(wide.played.blue, expected.blue, 1e-4);
  EXPECT_GT(wide.played.red, 1.0F);
  EXPECT_LT(wide.played.blue, 0.0F);
  EXPECT_NEAR(wide.text_primary.red, srgb.text_primary.red, 1e-4);
  EXPECT_NEAR(wide.text_primary.green, srgb.text_primary.green, 1e-4);
  EXPECT_NEAR(wide.text_primary.blue, srgb.text_primary.blue, 1e-4);
  EXPECT_FLOAT_EQ(wide.target, srgb.target);
}

TEST(AnimationTest, ChromeFadeRunsForTheMotionDuration) {
  const Style style = testing::ThemeStyle();
  ChromeFade fade;
  EXPECT_FLOAT_EQ(fade.Advance(true, 0, style), 1.0F);
  EXPECT_FLOAT_EQ(fade.Advance(false, 1000, style), 1.0F);
  const float middle = fade.Advance(false, 1000 + (style.fade_us / 2), style);
  EXPECT_GT(middle, 0.0F);
  EXPECT_LT(middle, 1.0F);
  EXPECT_FALSE(fade.Settled());
  EXPECT_FLOAT_EQ(fade.Advance(false, 1000 + style.fade_us, style), 0.0F);
  EXPECT_TRUE(fade.Settled());
}

TEST(AnimationTest, ASnappedFadeStaysSettledUntilItsGoalChanges) {
  const Style style = testing::ThemeStyle();
  ChromeFade fade;
  EXPECT_FLOAT_EQ(fade.Advance(false, 0, style), 0.0F);
  fade.Snap(true);
  EXPECT_FLOAT_EQ(fade.Advance(true, 0, style), 1.0F);
  EXPECT_TRUE(fade.Settled());
  EXPECT_FLOAT_EQ(fade.Advance(false, 1000, style), 1.0F);
  EXPECT_FALSE(fade.Settled());
}

TEST(AnimationTest, ReducedMotionTurnsFadesAndSpinnersOff) {
  umbra::theme::Selection selection;
  selection.contexts.reduced_motion = true;
  const Style style = testing::ThemeStyle(selection);
  EXPECT_EQ(style.fade_us, 0);
  EXPECT_EQ(style.spinner_period_us, 0);
  ChromeFade fade;
  EXPECT_FLOAT_EQ(fade.Advance(true, 0, style), 1.0F);
  EXPECT_FLOAT_EQ(fade.Advance(false, 1, style), 0.0F);
  EXPECT_FLOAT_EQ(SpinnerPhase(123456, style.spinner_period_us), 0.0F);
}

TEST(MotionTest, TheSettingDecidesUnlessItFollowsThePlatform) {
  using umbra::settings::UiMotionReduce;
  EXPECT_TRUE(ReducesMotion(UiMotionReduce::kAlways, false));
  EXPECT_FALSE(ReducesMotion(UiMotionReduce::kNever, true));
  EXPECT_TRUE(ReducesMotion(UiMotionReduce::kPlatform, true));
  EXPECT_FALSE(ReducesMotion(UiMotionReduce::kPlatform, false));
}

TEST(MotionTest, TheSystemPreferenceIsReadAtMostOncePerInterval) {
  int reads = 0;
  bool reduced = false;
  SystemMotionPreference preference([&] {
    ++reads;
    return reduced;
  });
  EXPECT_FALSE(preference.Reduced(0));
  reduced = true;
  EXPECT_FALSE(preference.Reduced(kSystemMotionRefreshUs - 1));
  EXPECT_EQ(reads, 1);
  EXPECT_TRUE(preference.Reduced(kSystemMotionRefreshUs));
  EXPECT_EQ(reads, 2);
  reduced = false;
  EXPECT_FALSE(preference.Reduced(10));
  EXPECT_EQ(reads, 3);
}

TEST(MotionTest, OnlyThePlatformSettingReportsTheSystemPreference) {
  using umbra::settings::UiMotionReduce;
  testing::DriverHarness harness;
  ReportSystemMotion(harness.Driver(), UiMotionReduce::kAlways, true);
  ReportSystemMotion(harness.Driver(), UiMotionReduce::kNever, true);
  EXPECT_FALSE(harness.Driver().State().system_reduced_motion);
  ReportSystemMotion(harness.Driver(), UiMotionReduce::kPlatform, true);
  EXPECT_TRUE(harness.Driver().State().system_reduced_motion);
  ReportSystemMotion(harness.Driver(), UiMotionReduce::kPlatform, false);
  EXPECT_FALSE(harness.Driver().State().system_reduced_motion);
}

class LayoutTest : public ::testing::Test {
 protected:
  Layout Compute(void (*scenario)(umbra::ui::Harness&), Size viewport,
                 const umbra::theme::Selection& selection = {},
                 Locale locale = Locale::kEnglish,
                 bool mirror_control_bar = true) {
    umbra::ui::UiConfig config;
    config.rtl = locale == Locale::kPseudoMirrored;
    config.mirror_control_bar = mirror_control_bar;
    config.theme_layout = theme_layout_;
    config.time_mode = time_mode_;
    if (configure_ != nullptr) {
      configure_(config);
    }
    harness_ = std::make_unique<umbra::ui::Harness>(config);
    scenario(*harness_);
    snapshot_ = harness_->Snapshot();
    style_ = testing::ThemeStyle(selection);
    catalogue_ = StringCatalogue(locale);
    LayoutInput input;
    input.viewport = viewport;
    input.view_model = snapshot_.get();
    input.style = &style_;
    input.shaper = &Shaper();
    input.catalogue = &catalogue_;
    return ComputeLayout(input);
  }

  std::unique_ptr<umbra::ui::Harness> harness_;
  std::shared_ptr<const umbra::ui::ViewModel> snapshot_;
  std::shared_ptr<const umbra::theme::ThemeLayout> theme_layout_ =
      testing::DefaultTheme().layout;
  umbra::ui::TimeMode time_mode_ = umbra::ui::TimeMode::kElapsedTotal;
  std::function<void(umbra::ui::UiConfig&)> configure_;
  Style style_;
  StringCatalogue catalogue_;
};

TEST_F(LayoutTest, EveryControlMeetsTheMinimumTargetAndStaysInside) {
  const Layout layout = Compute(testing::Playing, Size{480, 270});
  const auto target = style_.target;
  ASSERT_GE(layout.controls.size(), 5U);
  for (const ControlLayout& control : layout.controls) {
    EXPECT_GE(control.hit.height, target);
    EXPECT_GE(control.hit.x, 0.0F);
    EXPECT_LE(control.hit.Right(), 480.0F);
    EXPECT_LE(control.hit.Bottom(), 270.0F);
    EXPECT_TRUE(layout.band.Intersected(control.hit).width > 0);
  }
}

TEST_F(LayoutTest, AdControlsDoNotIntersectTheProviderReservedRegion) {
  harness_ = std::make_unique<umbra::ui::Harness>();
  harness_->Prepare(true);
  harness_->Send(
      umbra::ui::AdBreakStarted{.owner = umbra::ui::AdInputOwner::kUi,
                                .skippable = true,
                                .countdown_seconds = 7,
                                .pod_index = 1,
                                .pod_size = 3});
  snapshot_ = harness_->Snapshot();
  style_ = testing::ThemeStyle();
  catalogue_ = StringCatalogue{};
  LayoutInput input;
  input.viewport = Size{480, 270};
  input.view_model = snapshot_.get();
  input.style = &style_;
  input.shaper = &Shaper();
  input.catalogue = &catalogue_;
  const Layout layout = ComputeLayout(input);
  ASSERT_FALSE(layout.provider_reserved.Empty());
  ASSERT_TRUE(layout.ad_position.has_value());
  ASSERT_TRUE(layout.ad_countdown.has_value());
  EXPECT_EQ(layout.ad_position->text, "Ad 1 of 3");
  EXPECT_EQ(layout.ad_countdown->text, "Skip in 7 seconds");
  for (const ControlLayout& control : layout.controls) {
    EXPECT_FALSE(layout.IntersectsProviderReserved(control.hit));
  }
}

TEST_F(LayoutTest, LearnMoreIsALabelledBandControlClearOfItsNeighbours) {
  harness_ = std::make_unique<umbra::ui::Harness>();
  harness_->Prepare(true);
  harness_->Send(
      umbra::ui::AdBreakStarted{.owner = umbra::ui::AdInputOwner::kUi,
                                .skippable = true,
                                .countdown_seconds = 7,
                                .pod_index = 1,
                                .pod_size = 3,
                                .click_through = true});
  harness_->Send(umbra::ui::AdSkipAvailable{});
  snapshot_ = harness_->Snapshot();
  style_ = testing::ThemeStyle();
  for (const Locale locale :
       {Locale::kEnglish, Locale::kRussian, Locale::kPseudoAccented,
        Locale::kPseudoMirrored}) {
    catalogue_ = StringCatalogue{locale};
    LayoutInput input;
    input.viewport = Size{480, 270};
    input.view_model = snapshot_.get();
    input.style = &style_;
    input.shaper = &Shaper();
    input.catalogue = &catalogue_;
    const Layout layout = ComputeLayout(input);
    const ControlLayout* learn_more =
        layout.Find(umbra::ui::ControlId::kAdLearnMore);
    ASSERT_NE(learn_more, nullptr);
    ASSERT_TRUE(learn_more->label.has_value());
    EXPECT_EQ(learn_more->label->text,
              catalogue_.Resolve("control.ad_learn_more", {}));
    EXPECT_EQ(learn_more->icon_id, IconId::kOpenExternal);
    EXPECT_GE(learn_more->hit.x, layout.band.x);
    EXPECT_LE(learn_more->hit.Right(), layout.band.Right());
    EXPECT_FALSE(layout.IntersectsProviderReserved(learn_more->hit));
    const float label_width =
        learn_more->label->shaped.advance * learn_more->label->font_size;
    EXPECT_GE(learn_more->label->origin.x, learn_more->icon.Right());
    EXPECT_LE(learn_more->label->origin.x + label_width,
              learn_more->hit.Right());
    for (const ControlLayout& other : layout.controls) {
      if (other.id == umbra::ui::ControlId::kAdLearnMore) {
        continue;
      }
      EXPECT_FALSE(learn_more->hit.Intersected(other.hit).width > 0 &&
                   learn_more->hit.Intersected(other.hit).height > 0)
          << static_cast<int>(other.id);
    }
  }
}

TEST_F(LayoutTest, LearnMoreIsAbsentWithoutAClickThrough) {
  harness_ = std::make_unique<umbra::ui::Harness>();
  harness_->Prepare(true);
  harness_->Send(
      umbra::ui::AdBreakStarted{.owner = umbra::ui::AdInputOwner::kUi});
  snapshot_ = harness_->Snapshot();
  style_ = testing::ThemeStyle();
  catalogue_ = StringCatalogue{};
  LayoutInput input;
  input.viewport = Size{480, 270};
  input.view_model = snapshot_.get();
  input.style = &style_;
  input.shaper = &Shaper();
  input.catalogue = &catalogue_;
  const Layout layout = ComputeLayout(input);
  EXPECT_EQ(layout.Find(umbra::ui::ControlId::kAdLearnMore), nullptr);
}

TEST_F(LayoutTest, AdBandUsesTokenGeometryAcrossFullscreenViewports) {
  harness_ = std::make_unique<umbra::ui::Harness>();
  harness_->Prepare(true);
  harness_->Send(
      umbra::ui::AdBreakStarted{.owner = umbra::ui::AdInputOwner::kUi,
                                .skippable = true,
                                .countdown_seconds = 7,
                                .pod_index = 1,
                                .pod_size = 3});
  snapshot_ = harness_->Snapshot();
  style_ = testing::ThemeStyle();
  catalogue_ = StringCatalogue{};
  LayoutInput input;
  input.viewport = Size{1920, 1080};
  input.view_model = snapshot_.get();
  input.style = &style_;
  input.shaper = &Shaper();
  input.catalogue = &catalogue_;
  const Layout layout = ComputeLayout(input);
  EXPECT_EQ(layout.band.width, input.viewport.width);
  EXPECT_FLOAT_EQ(layout.band.Bottom(), input.viewport.height);
  EXPECT_GT(layout.band.height, 0.0F);
  EXPECT_EQ(layout.provider_reserved.width, input.viewport.width);
  EXPECT_FLOAT_EQ(layout.provider_reserved.Bottom(), layout.band.y);
  ASSERT_TRUE(layout.ad_position.has_value());
  ASSERT_TRUE(layout.ad_countdown.has_value());
  EXPECT_LT(layout.ad_position->origin.x, layout.ad_countdown->origin.x);
  EXPECT_LT(layout.ad_position->origin.y, layout.band.Bottom());
  EXPECT_LT(layout.ad_countdown->origin.y, layout.band.Bottom());
}

TEST_F(LayoutTest, PointerInputInsideTheProviderRegionIsNotForwarded) {
  harness_ = std::make_unique<umbra::ui::Harness>();
  harness_->Prepare(true);
  harness_->Send(
      umbra::ui::AdBreakStarted{.owner = umbra::ui::AdInputOwner::kProvider});
  snapshot_ = harness_->Snapshot();
  style_ = testing::ThemeStyle();
  catalogue_ = StringCatalogue{};
  LayoutInput input;
  input.viewport = Size{480, 270};
  input.view_model = snapshot_.get();
  input.style = &style_;
  input.shaper = &Shaper();
  input.catalogue = &catalogue_;
  const Layout layout = ComputeLayout(input);
  InputTranslator translator;
  SDL_Event event{};
  event.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
  event.button.button = SDL_BUTTON_LEFT;
  event.button.x = 10;
  event.button.y = 10;
  EXPECT_TRUE(translator.Translate(event, layout, true).empty());
  event.type = SDL_EVENT_MOUSE_BUTTON_UP;
  EXPECT_TRUE(translator.Translate(event, layout, true).empty());

  SDL_Event wheel{};
  wheel.type = SDL_EVENT_MOUSE_WHEEL;
  wheel.wheel.y = -1;
  const Point reserved = layout.provider_reserved.Centre();
  wheel.wheel.mouse_x = reserved.x;
  wheel.wheel.mouse_y = reserved.y;
  EXPECT_TRUE(translator.Translate(wheel, layout, true).empty());

  const Point band = layout.band.Centre();
  wheel.wheel.mouse_x = band.x;
  wheel.wheel.mouse_y = band.y;
  const auto inputs = translator.Translate(wheel, layout, true);
  ASSERT_EQ(inputs.size(), 1U);
  const auto* intent = std::get_if<umbra::ui::Intent>(&inputs.front());
  ASSERT_NE(intent, nullptr);
  const auto* steps = std::get_if<umbra::ui::VolumeSteps>(intent);
  ASSERT_NE(steps, nullptr);
  EXPECT_EQ(steps->steps, -1);
}

TEST(InputTranslatorTest, EscapeLeavesFullscreenDuringAnAdBreak) {
  umbra::ui::Harness harness;
  harness.Prepare(true);
  harness.Send(umbra::ui::AdBreakStarted{.owner = umbra::ui::AdInputOwner::kUi,
                                         .skippable = true,
                                         .countdown_seconds = 7,
                                         .pod_index = 1,
                                         .pod_size = 3});
  harness.Send(umbra::ui::PresentationChanged{
      .mode = umbra::ui::PresentationMode::kFullscreen});
  harness.ClearEffects();
  InputTranslator translator;
  const Layout layout;
  SDL_Event event{};
  event.type = SDL_EVENT_KEY_DOWN;
  event.key.key = SDLK_ESCAPE;
  const std::vector<umbra::ui::Input> inputs =
      translator.Translate(event, layout, true, true);
  ASSERT_EQ(inputs.size(), 1U);
  ASSERT_TRUE(std::holds_alternative<umbra::ui::Intent>(inputs.front()));
  EXPECT_TRUE(std::holds_alternative<umbra::ui::ToggleFullscreen>(
      std::get<umbra::ui::Intent>(inputs.front())));
  harness.Send(inputs.front());
  std::vector<umbra::ui::RequestPresentation> requests;
  for (const umbra::ui::SequencedEffect& sequenced : harness.Effects()) {
    if (const auto* request =
            std::get_if<umbra::ui::RequestPresentation>(&sequenced.effect)) {
      requests.push_back(*request);
    }
  }
  ASSERT_EQ(requests.size(), 1U);
  EXPECT_EQ(requests.front().mode, umbra::ui::PresentationMode::kInline);
  harness.Send(umbra::ui::PresentationChanged{
      .mode = umbra::ui::PresentationMode::kInline});
  EXPECT_TRUE(harness.Snapshot()->modes.ad_active);
}

TEST_F(LayoutTest, ControlsDoNotOverlap) {
  const Layout layout = Compute(testing::Playing, Size{480, 270});
  for (std::size_t first = 0; first < layout.controls.size(); ++first) {
    for (std::size_t second = first + 1; second < layout.controls.size();
         ++second) {
      const Rect overlap = layout.controls.at(first).hit.Intersected(
          layout.controls.at(second).hit);
      EXPECT_TRUE(overlap.Empty()) << first << " and " << second;
    }
  }
  ASSERT_TRUE(layout.time_box.has_value());
  for (const ControlLayout& control : layout.controls) {
    EXPECT_TRUE(control.hit.Intersected(*layout.time_box).Empty());
  }
}

TEST_F(LayoutTest, LeadingControlsRunLeftToRightAndTrailingSitAtTheRight) {
  const Layout layout = Compute(testing::Playing, Size{480, 270});
  const ControlLayout* play = layout.Find(umbra::ui::ControlId::kPlayPause);
  const ControlLayout* mute = layout.Find(umbra::ui::ControlId::kMute);
  const ControlLayout* fullscreen =
      layout.Find(umbra::ui::ControlId::kFullscreen);
  ASSERT_NE(play, nullptr);
  ASSERT_NE(mute, nullptr);
  ASSERT_NE(fullscreen, nullptr);
  EXPECT_LT(play->hit.x, mute->hit.x);
  EXPECT_GT(fullscreen->hit.x, mute->hit.x);
  EXPECT_LE(fullscreen->hit.Right(), 480.0F);
  const ControlLayout* seek = layout.Find(umbra::ui::ControlId::kSeekBar);
  ASSERT_NE(seek, nullptr);
  EXPECT_LT(seek->hit.Bottom(), play->hit.y + 1.0F);
}

TEST_F(LayoutTest, RightToLeftMirrorsTargetsAndSliderCoordinatesTogether) {
  const Size viewport{480, 270};
  const Layout plain = Compute(testing::Playing, viewport);
  const Layout mirrored =
      Compute(testing::Playing, viewport, {}, Locale::kPseudoMirrored);
  const Layout menus_only =
      Compute(testing::Playing, viewport, {}, Locale::kPseudoMirrored, false);
  for (const ControlLayout& control : plain.controls) {
    const ControlLayout* reversed = mirrored.Find(control.id);
    ASSERT_NE(reversed, nullptr);
    EXPECT_FLOAT_EQ(reversed->hit.x, viewport.width - control.hit.Right());
    EXPECT_EQ(mirrored.HitTest(reversed->hit.Centre()), control.id);
    const ControlLayout* unchanged = menus_only.Find(control.id);
    ASSERT_NE(unchanged, nullptr);
    EXPECT_EQ(control.hit, unchanged->hit);
    if (control.slider) {
      EXPECT_DOUBLE_EQ(SliderFraction(*reversed, reversed->track.x), 1.0);
      EXPECT_DOUBLE_EQ(SliderFraction(*reversed, reversed->track.Right()), 0.0);
      EXPECT_DOUBLE_EQ(SliderFraction(*unchanged, unchanged->track.x), 0.0);
    }
  }
}

TEST(StringsTest, WindowDirectionFollowsThePreferredLanguage) {
  EXPECT_TRUE(IsRightToLeftLanguage("ar"));
  EXPECT_TRUE(IsRightToLeftLanguage("he"));
  EXPECT_TRUE(IsRightToLeftLanguage("he-IL"));
  EXPECT_TRUE(IsRightToLeftLanguage("az-Arab"));
  EXPECT_FALSE(IsRightToLeftLanguage("ar-Latn"));
  EXPECT_FALSE(IsRightToLeftLanguage("en"));
  EXPECT_FALSE(IsRightToLeftLanguage(""));
}

void PlayingWithMenu(umbra::ui::Harness& harness) {
  testing::Playing(harness);
  harness.Send(umbra::ui::SetMenu{.root = umbra::ui::BuildPlayerMenu({}, "")});
}

TEST_F(LayoutTest, ANarrowWindowShortensTheVolumeSliderBeforeAnythingMoves) {
  const Layout wide = Compute(testing::Playing, Size{960, 540});
  const Layout narrow = Compute(testing::Playing, Size{400, 270});
  const ControlLayout* volume = narrow.Find(umbra::ui::ControlId::kVolume);
  const ControlLayout* play = narrow.Find(umbra::ui::ControlId::kPlayPause);
  ASSERT_NE(volume, nullptr);
  ASSERT_NE(play, nullptr);
  EXPECT_LT(volume->hit.width,
            wide.Find(umbra::ui::ControlId::kVolume)->hit.width);
  EXPECT_GE(volume->hit.width, style_.target);
  EXPECT_TRUE(narrow.time_box.has_value());
  EXPECT_FLOAT_EQ(narrow.band.height, wide.band.height);
}

TEST_F(LayoutTest, ANarrowerWindowDropsTheClockBeforeAnyControl) {
  const Layout narrow = Compute(PlayingWithMenu, Size{320, 200});
  EXPECT_FALSE(narrow.time_box.has_value());
  const ControlLayout* play = narrow.Find(umbra::ui::ControlId::kPlayPause);
  ASSERT_NE(play, nullptr);
  for (const auto id :
       {umbra::ui::ControlId::kMute, umbra::ui::ControlId::kVolume,
        umbra::ui::ControlId::kSettings, umbra::ui::ControlId::kFullscreen}) {
    const ControlLayout* control = narrow.Find(id);
    ASSERT_NE(control, nullptr);
    EXPECT_FLOAT_EQ(control->hit.y, play->hit.y);
    EXPECT_LE(control->hit.Right(), 320.0F);
  }
}

TEST_F(LayoutTest, ControlsThatDoNotFitOneRowWrapInTheirOrder) {
  const Layout wide = Compute(PlayingWithMenu, Size{320, 270});
  const Layout narrow = Compute(PlayingWithMenu, Size{200, 270});
  ASSERT_EQ(narrow.controls.size(), wide.controls.size());
  EXPECT_GT(narrow.band.height, wide.band.height);
  const ControlLayout* play = narrow.Find(umbra::ui::ControlId::kPlayPause);
  const ControlLayout* fullscreen =
      narrow.Find(umbra::ui::ControlId::kFullscreen);
  ASSERT_NE(play, nullptr);
  ASSERT_NE(fullscreen, nullptr);
  EXPECT_GT(fullscreen->hit.y, play->hit.y);
  EXPECT_FLOAT_EQ(fullscreen->hit.Right(), 200.0F - style_.medium);
  for (const ControlLayout& control : narrow.controls) {
    EXPECT_GE(control.hit.x, 0.0F);
    EXPECT_LE(control.hit.Right(), 200.0F);
    EXPECT_TRUE(narrow.band.Intersected(control.hit).height > 0);
  }
}

TEST_F(LayoutTest, ASingleRowLayoutMovesProgressUpBeforeDroppingTheClocks) {
  theme_layout_ = testing::ExampleLayout("thread", "inline");
  time_mode_ = umbra::ui::TimeMode::kSplitRemaining;
  const Layout layout = Compute(PlayingWithMenu, Size{400, 270});
  const ControlLayout* seek = layout.Find(umbra::ui::ControlId::kSeekBar);
  const ControlLayout* play = layout.Find(umbra::ui::ControlId::kPlayPause);
  const ControlLayout* fullscreen =
      layout.Find(umbra::ui::ControlId::kFullscreen);
  ASSERT_NE(seek, nullptr);
  ASSERT_NE(play, nullptr);
  ASSERT_NE(fullscreen, nullptr);
  EXPECT_FLOAT_EQ(seek->hit.Bottom(), play->hit.y);
  EXPECT_FLOAT_EQ(seek->hit.x, style_.medium);
  EXPECT_FLOAT_EQ(seek->hit.Right(), 400.0F - style_.medium);
  EXPECT_FLOAT_EQ(fullscreen->hit.y, play->hit.y);
  EXPECT_TRUE(layout.time_box.has_value());
  EXPECT_TRUE(layout.secondary_time_box.has_value());
}

TEST_F(LayoutTest, TokenModesChangeTheMetricsWithoutRendererChanges) {
  umbra::theme::Selection tv;
  tv.contexts.density = "tv";
  const Layout desktop = Compute(testing::Paused, Size{960, 540});
  const Layout big = Compute(testing::Paused, Size{960, 540}, tv);
  EXPECT_GT(big.controls.front().hit.height, 0.0F);
  EXPECT_GT(big.band.height, desktop.band.height);
}

TEST_F(LayoutTest, ErrorPanelIsCentredAndStartAligned) {
  const Layout layout = Compute(testing::Failed, Size{480, 270});
  ASSERT_TRUE(layout.error.has_value());
  const Rect panel = layout.error->panel;
  EXPECT_NEAR(panel.Centre().x, 240.0F, 0.5F);
  EXPECT_NEAR(panel.Centre().y, layout.band.y / 2, 0.5F);
  EXPECT_LT(layout.error->icon.x, panel.Centre().x);
  ASSERT_FALSE(layout.error->title.empty());
  EXPECT_FALSE(layout.error->title.front().shaped.glyphs.empty());
  const Layout mirrored =
      Compute(testing::Failed, Size{480, 270}, {}, Locale::kPseudoMirrored);
  ASSERT_TRUE(mirrored.error.has_value());
  EXPECT_GT(mirrored.error->icon.x, mirrored.error->panel.Centre().x);
}

TEST_F(LayoutTest, ErrorTextWrapsToStayInsideThePanelAtNarrowViewports) {
  const std::vector<Locale> locales = {Locale::kEnglish, Locale::kRussian,
                                       Locale::kPseudoAccented,
                                       Locale::kPseudoMirrored};
  for (const Locale locale : locales) {
    for (const float width : {320.0F, 200.0F, 120.0F}) {
      for (auto* scenario : {&testing::Failed<umbra::ui::Harness>,
                             &testing::FailedOther<umbra::ui::Harness>}) {
        SCOPED_TRACE(::testing::Message()
                     << "locale " << static_cast<int>(locale) << " width "
                     << width);
        const Layout layout = Compute(scenario, Size{width, 270}, {}, locale);
        ASSERT_TRUE(layout.error.has_value());
        const ErrorLayout& error = *layout.error;
        EXPECT_GE(error.panel.x, 0.0F);
        EXPECT_LE(error.panel.Right(), width + 0.01F);
        ASSERT_FALSE(error.title.empty());
        ASSERT_FALSE(error.message.empty());
        for (const std::vector<TextBlock>* group :
             {&error.title, &error.message}) {
          for (const TextBlock& line : *group) {
            const float advance = line.shaped.advance * line.font_size;
            EXPECT_GE(line.origin.x, error.panel.x) << line.text;
            EXPECT_LE(line.origin.x + advance, error.panel.Right() + 0.01F)
                << line.text;
            EXPECT_LE(line.origin.y, error.panel.Bottom()) << line.text;
          }
        }
      }
    }
  }
}

TEST_F(LayoutTest, WrappedErrorMessageKeepsTheTrailingErrorCode) {
  const Layout layout =
      Compute(testing::FailedOther, Size{320, 270}, {}, Locale::kRussian);
  ASSERT_TRUE(layout.error.has_value());
  EXPECT_GT(layout.error->message.size(), 1U);
  std::string joined;
  for (const TextBlock& line : layout.error->message) {
    if (!joined.empty()) {
      joined += ' ';
    }
    joined += line.text;
  }
  EXPECT_EQ(joined, "Воспроизведение остановлено. Ошибка 2001.");
  const Layout wide =
      Compute(testing::FailedOther, Size{1280, 270}, {}, Locale::kRussian);
  ASSERT_TRUE(wide.error.has_value());
  EXPECT_EQ(wide.error->message.size(), 1U);
  EXPECT_GT(layout.error->panel.height, wide.error->panel.height);
}

TEST(TextWrapTest, KeepsShortTextOnOneLineAndWrapsAtSpaces) {
  const TextShaper& shaper = Shaper();
  const std::string text = "Playback stopped. Error 2001.";
  const float full = shaper.Shape(text, TextDirection::kLeftToRight).advance;
  EXPECT_EQ(WrapText(shaper, TextDirection::kLeftToRight, text, 1.0F, full + 1),
            std::vector<std::string>{text});
  EXPECT_EQ(WrapText(shaper, TextDirection::kLeftToRight, text, 1.0F, 0.0F),
            std::vector<std::string>{text});
  const std::vector<std::string> lines =
      WrapText(shaper, TextDirection::kLeftToRight, text, 1.0F, full * 0.6F);
  ASSERT_GT(lines.size(), 1U);
  std::string joined;
  for (const std::string& line : lines) {
    EXPECT_LE(shaper.Shape(line, TextDirection::kLeftToRight).advance,
              full * 0.6F);
    joined += joined.empty() ? line : " " + line;
  }
  EXPECT_EQ(joined, text);
}

TEST(TextWrapTest, BreaksOverlongWordsOnCodePointBoundaries) {
  const TextShaper& shaper = Shaper();
  const std::string word = "Воспроизведение";
  const float full = shaper.Shape(word, TextDirection::kLeftToRight).advance;
  const std::vector<std::string> lines =
      WrapText(shaper, TextDirection::kLeftToRight, word, 1.0F, full / 3);
  ASSERT_GT(lines.size(), 1U);
  std::string joined;
  for (const std::string& line : lines) {
    EXPECT_FALSE(line.empty());
    EXPECT_NE(static_cast<unsigned char>(line.front()) & 0xC0, 0x80);
    joined += line;
  }
  EXPECT_EQ(joined, word);
}

TEST(TextWrapTest, CollapsesRepeatedSpacesAndNeverReturnsNoLines) {
  const TextShaper& shaper = Shaper();
  EXPECT_EQ(
      WrapText(shaper, TextDirection::kLeftToRight, "   ", 1.0F, 0.001F).size(),
      1U);
  const std::vector<std::string> lines =
      WrapText(shaper, TextDirection::kLeftToRight, "aa    bb", 1.0F, 0.001F);
  for (const std::string& line : lines) {
    EXPECT_FALSE(line.empty());
  }
}

TEST_F(LayoutTest, AnUnbreakableErrorWordIsBrokenAtCharacterBoundaries) {
  const Layout layout =
      Compute(testing::FailedOther, Size{60, 270}, {}, Locale::kRussian);
  ASSERT_TRUE(layout.error.has_value());
  std::string joined;
  for (const TextBlock& line : layout.error->message) {
    joined += line.text;
    EXPECT_FALSE(line.text.empty());
  }
  EXPECT_NE(joined.find("Воспроизведение"), std::string::npos);
}

TEST_F(LayoutTest, SpinnerOnlyAppearsWhileBuffering) {
  EXPECT_FALSE(Compute(testing::Playing, Size{480, 270}).spinner.has_value());
  const Layout layout = Compute(testing::Buffering, Size{480, 270});
  ASSERT_TRUE(layout.spinner.has_value());
  EXPECT_NEAR(layout.spinner->centre.x, 240.0F, 0.01F);
}

TEST_F(LayoutTest, HitTestAndSliderFractions) {
  const Layout layout = Compute(testing::Playing, Size{480, 270});
  const ControlLayout* seek = layout.Find(umbra::ui::ControlId::kSeekBar);
  ASSERT_NE(seek, nullptr);
  EXPECT_EQ(layout.HitTest(seek->hit.Centre()), umbra::ui::ControlId::kSeekBar);
  EXPECT_FALSE(layout.HitTest(Point{1, 1}).has_value());
  EXPECT_DOUBLE_EQ(SliderFraction(*seek, seek->track.x - 50), 0.0);
  EXPECT_DOUBLE_EQ(SliderFraction(*seek, seek->track.Right() + 50), 1.0);
  EXPECT_NEAR(SliderFraction(*seek, seek->track.x + (seek->track.width / 2)),
              0.5, 1e-6);
}

class ComposeTest : public LayoutTest {
 protected:
  DrawList Run(void (*scenario)(umbra::ui::Harness&), float chrome_alpha,
               std::int64_t now_us = 0, Locale locale = Locale::kEnglish) {
    const Layout layout = Compute(scenario, Size{480, 270}, {}, locale);
    layout_ = layout;
    FrameInput input;
    input.view_model = snapshot_.get();
    input.layout = &layout_;
    input.style = &style_;
    input.shaper = &Shaper();
    input.catalogue = &catalogue_;
    input.now_us = now_us;
    input.chrome_alpha = chrome_alpha;
    input.animator = animator_;
    return Compose(input);
  }

  DrawList RunSurfaces(const SurfaceStyle& surface, float chrome_alpha = 1) {
    layout_ = Compute(testing::Playing, Size{480, 270});
    EXPECT_FALSE(layout_.surfaces.empty());
    for (const SurfaceArea& area : layout_.surfaces) {
      style_.surfaces[area.surface] = surface;
    }
    FrameInput input;
    input.view_model = snapshot_.get();
    input.layout = &layout_;
    input.style = &style_;
    input.shaper = &Shaper();
    input.catalogue = &catalogue_;
    input.chrome_alpha = chrome_alpha;
    input.glass_surfaces = glass_surfaces_;
    return Compose(input);
  }

  static SurfaceStyle Surface(umbra::theme::SurfaceKind kind,
                              const Rgba& colour) {
    SurfaceStyle surface;
    surface.kind = kind;
    surface.colour = colour;
    return surface;
  }

  static SurfaceStyle Glass() {
    SurfaceStyle surface;
    surface.kind = umbra::theme::SurfaceKind::kGlass;
    surface.tint = Rgba{1, 0, 0, 0.25F};
    surface.fallback = Rgba{0, 1, 0, 1};
    surface.blur_radius = 24.0F;
    surface.filter.operations.at(0) = penumbra::VideoFilterOperation{
        .kind = penumbra::VideoFilterKind::kSaturate,
        .amount = 1.5F,
        .colour = {}};
    surface.filter.operation_count = 1;
    return surface;
  }

  static std::vector<GlassCommand> GlassOf(const DrawList& list) {
    std::vector<GlassCommand> glass;
    for (const DrawCommand& command : list.Commands()) {
      if (const auto* found = std::get_if<GlassCommand>(&command)) {
        glass.push_back(*found);
      }
    }
    return glass;
  }

  static std::size_t Fills(const DrawList& list, const Rgba& colour) {
    std::size_t count = 0;
    for (const DrawCommand& command : list.Commands()) {
      const auto* box = std::get_if<RoundedRectCommand>(&command);
      if (box != nullptr && box->fill == colour) {
        ++count;
      }
    }
    return count;
  }

  DrawList Captions(const std::vector<umbra::player::TextCue>& cues,
                    std::int64_t media_time_us) {
    return RunCaptions(cues, media_time_us, Size{480, 270});
  }

  DrawList RunCaptions(const std::vector<umbra::player::TextCue>& cues,
                       std::int64_t media_time_us, Size viewport,
                       penumbra::CaptionPreferences preferences = {},
                       Rect video_rect = {}, float chrome_alpha = 0,
                       CaptionLayoutOptions caption_layout = {},
                       const CaptionFonts* fonts = nullptr) {
    layout_ = Compute(testing::Playing, viewport);
    FrameInput input;
    input.view_model = snapshot_.get();
    input.layout = &layout_;
    input.style = &style_;
    input.shaper = &Shaper();
    input.catalogue = &catalogue_;
    input.chrome_alpha = chrome_alpha;
    input.viewport = viewport;
    input.video_rect = video_rect;
    input.caption_fonts = fonts;
    input.captions = &cues;
    input.media_time_us = media_time_us;
    input.caption_preferences = preferences;
    input.caption_layout = caption_layout;
    return Compose(input);
  }

  DrawList RunBitmaps(
      const std::vector<std::shared_ptr<const umbra::player::BitmapCue>>&
          bitmaps,
      std::int64_t media_time_us, Size viewport, Rect video_rect = {},
      float chrome_alpha = 0, CaptionLayoutOptions caption_layout = {},
      penumbra::CaptionPreferences preferences = {}) {
    layout_ = Compute(testing::Playing, viewport);
    FrameInput input;
    input.view_model = snapshot_.get();
    input.layout = &layout_;
    input.style = &style_;
    input.shaper = &Shaper();
    input.catalogue = &catalogue_;
    input.chrome_alpha = chrome_alpha;
    input.viewport = viewport;
    input.video_rect = video_rect;
    input.caption_bitmaps = &bitmaps;
    input.media_time_us = media_time_us;
    input.caption_preferences = preferences;
    input.caption_layout = caption_layout;
    return Compose(input);
  }

  const ThemeAnimator* animator_ = nullptr;
  bool glass_surfaces_ = false;
  Layout layout_;
};

TEST_F(ComposeTest, DrawsAGlassSurfaceAsGlassWhereGlassIsOn) {
  glass_surfaces_ = true;
  const DrawList list = RunSurfaces(Glass());
  const std::vector<GlassCommand> glass = GlassOf(list);
  ASSERT_EQ(glass.size(), layout_.surfaces.size());
  EXPECT_EQ(glass.front().rect, layout_.surfaces.front().area);
  EXPECT_EQ(glass.front().filter, Glass().filter);
  EXPECT_EQ(glass.front().blur_radius, 24.0F);
  EXPECT_EQ(glass.front().tint, Glass().tint);
  EXPECT_EQ(glass.front().fallback, Glass().fallback);
  EXPECT_FLOAT_EQ(glass.front().opacity, 1.0F);
  EXPECT_EQ(Fills(list, Glass().fallback), 0U);
}

TEST_F(ComposeTest, PaintsTheFallbackForAGlassSurfaceWhereGlassIsOff) {
  const DrawList list = RunSurfaces(Glass());
  EXPECT_TRUE(GlassOf(list).empty());
  EXPECT_EQ(Fills(list, Glass().fallback), layout_.surfaces.size());
}

TEST_F(ComposeTest, DrawsNoGlassOnceTheControlsAreHidden) {
  glass_surfaces_ = true;
  EXPECT_TRUE(GlassOf(RunSurfaces(Glass(), 0)).empty());
}

TEST_F(ComposeTest, PaintsSolidAndScrimSurfacesInTheirOwnColour) {
  const Rgba colour{0, 0, 1, 1};
  for (const umbra::theme::SurfaceKind kind :
       {umbra::theme::SurfaceKind::kSolid, umbra::theme::SurfaceKind::kScrim}) {
    const DrawList list = RunSurfaces(Surface(kind, colour));
    EXPECT_EQ(Fills(list, colour), layout_.surfaces.size());
  }
}

TEST_F(ComposeTest, PaintsNothingForASurfaceOfKindNone) {
  const std::size_t painted =
      RunSurfaces(Surface(umbra::theme::SurfaceKind::kSolid, Rgba{0, 0, 1, 1}))
          .Commands()
          .size();
  EXPECT_EQ(RunSurfaces(SurfaceStyle{}).Commands().size(),
            painted - layout_.surfaces.size());
}

TEST(SurfaceStyleTest, ReadsTheGlassDockOfAnOfficialTheme) {
  const std::optional<DesktopTheme> theme = testing::CommittedTheme("edge");
  ASSERT_TRUE(theme.has_value());
  const absl::StatusOr<Style> style = StyleOf(*theme->feed);
  ASSERT_TRUE(style.ok()) << style.status();
  const auto dock = style->surfaces.find("dock");
  ASSERT_NE(dock, style->surfaces.end());
  EXPECT_EQ(dock->second.kind, umbra::theme::SurfaceKind::kGlass);
  EXPECT_EQ(dock->second.blur_radius, 24.0F);
  ASSERT_EQ(dock->second.filter.operation_count, 2U);
  EXPECT_EQ(dock->second.filter.operations.at(0).kind,
            penumbra::VideoFilterKind::kSaturate);
  EXPECT_EQ(dock->second.filter.operations.at(1).kind,
            penumbra::VideoFilterKind::kNoise);
  EXPECT_GT(dock->second.fallback.alpha, 0.0F);
  const auto bare = style->surfaces.find("bare");
  ASSERT_NE(bare, style->surfaces.end());
  EXPECT_EQ(bare->second.kind, umbra::theme::SurfaceKind::kNone);
}

umbra::player::TextCue CaptionCue(std::string text) {
  umbra::player::TextCue cue;
  cue.start_time = 0;
  cue.end_time = 1;
  umbra::player::StyledTextRun run;
  run.text = std::move(text);
  cue.runs.push_back(std::move(run));
  return cue;
}

umbra::player::TextCue PercentLineCue(std::string text, double line) {
  auto cue = CaptionCue(std::move(text));
  cue.snap_to_lines = false;
  cue.line_auto = false;
  cue.line = line;
  return cue;
}

std::vector<Rect> CaptionBoxes(const DrawList& list) {
  std::vector<Rect> boxes;
  for (const DrawCommand& command : list.Commands()) {
    if (const auto* box = std::get_if<RoundedRectCommand>(&command)) {
      boxes.push_back(box->rect);
    }
  }
  return boxes;
}

std::shared_ptr<const ThemeSources> SpinningTheme() {
  auto theme = std::make_shared<ThemeSources>();
  umbra::theme::ResolvedTrack turn;
  turn.target = "icon";
  turn.property = umbra::theme::AnimationProperty::kRotate;
  const umbra::theme::ResolvedKeyframe first;
  umbra::theme::ResolvedKeyframe last;
  last.offset = 1;
  last.numbers = {360, 0};
  turn.keyframes = {first, last};
  umbra::theme::ResolvedAnimation loading;
  loading.is_loop = true;
  loading.duration_ms = 1000;
  loading.tracks = {turn};
  theme->animations.emplace("buffering", loading);
  theme->slots.emplace("buffering");
  return theme;
}

std::size_t DrawnSpinners(const DrawList& list) {
  return static_cast<std::size_t>(
      std::ranges::count_if(list.Commands(), [](const DrawCommand& command) {
        const auto* icon = std::get_if<IconCommand>(&command);
        return icon != nullptr && icon->icon == IconId::kSpinner;
      }));
}

TEST_F(ComposeTest, AThemeLoopTurnsTheSpinnerIconInsteadOfTheDots) {
  const DrawList dots = Run(testing::Buffering, 0);
  EXPECT_EQ(DrawnSpinners(dots), 0U);

  ThemeAnimator animator;
  animator.SetTheme(SpinningTheme());
  umbra::ui::ViewModel looping = *snapshot_;
  looping.animations.loops = {
      umbra::ui::AnimationLoop{.slot = umbra::ui::AnimationSlot::kBuffering,
                               .static_icon = false,
                               .reduced = false}};
  animator.Update(looping, 0);
  animator_ = &animator;
  const DrawList turned = Run(testing::Buffering, 0, 250'000);
  EXPECT_EQ(DrawnSpinners(turned), 1U);
  const bool moved =
      std::ranges::any_of(turned.Commands(), [](const DrawCommand& command) {
        return std::holds_alternative<PushMotionCommand>(command);
      });
  EXPECT_TRUE(moved);
}

void AnAdBreak(umbra::ui::Harness& harness) {
  harness.Prepare(true);
  harness.Send(umbra::ui::AdBreakStarted{.owner = umbra::ui::AdInputOwner::kUi,
                                         .skippable = true,
                                         .countdown_seconds = 7,
                                         .pod_index = 1,
                                         .pod_size = 3});
}

std::shared_ptr<const ThemeSources> SlidingTheme() {
  auto theme = std::make_shared<ThemeSources>();
  umbra::theme::ResolvedTrack rise;
  rise.target = "region";
  rise.property = umbra::theme::AnimationProperty::kTranslate;
  umbra::theme::ResolvedKeyframe first;
  first.numbers = {0, -1};
  umbra::theme::ResolvedKeyframe last;
  last.offset = 1;
  rise.keyframes = {first, last};
  umbra::theme::ResolvedAnimation show;
  show.duration_ms = 1000;
  show.tracks = {rise};
  rise.target = "icon";
  umbra::theme::ResolvedAnimation seek = show;
  seek.tracks = {rise};
  theme->animations.emplace("controls.show", show);
  theme->animations.emplace("seek", seek);
  theme->slots = {"controls.show", "seek"};
  return theme;
}

umbra::ui::ViewModel Starting(umbra::ui::AnimationSlot slot) {
  umbra::ui::ViewModel view_model;
  umbra::ui::AnimationStart start;
  start.sequence = 1;
  start.slot = slot;
  view_model.animations.starts.push_back(start);
  return view_model;
}

TEST_F(ComposeTest, SeekFeedbackStaysOffTheScreenDuringAnAd) {
  ThemeAnimator animator;
  animator.SetTheme(SlidingTheme());
  animator.Update(Starting(umbra::ui::AnimationSlot::kSeek), 0);
  animator_ = &animator;
  const auto feedback = [](const DrawList& list) {
    return std::ranges::any_of(list.Commands(), [](const DrawCommand& command) {
      const auto* icon = std::get_if<IconCommand>(&command);
      return icon != nullptr && icon->icon == IconId::kSeekForward;
    });
  };
  EXPECT_TRUE(feedback(Run(testing::Playing, 0, 100'000)));
  EXPECT_FALSE(feedback(Run(AnAdBreak, 0, 100'000)));
}

TEST_F(ComposeTest, MovingAdControlsAreClippedToTheAdBand) {
  ThemeAnimator animator;
  animator.SetTheme(SlidingTheme());
  animator.Update(Starting(umbra::ui::AnimationSlot::kControlsShow), 0);
  animator_ = &animator;
  const auto held = [this](const DrawList& list) {
    return std::ranges::any_of(
        list.Commands(), [this](const DrawCommand& command) {
          const auto* clip = std::get_if<PushClipCommand>(&command);
          return clip != nullptr && clip->rect == layout_.band;
        });
  };
  EXPECT_TRUE(held(Run(AnAdBreak, 1, 100'000)));
  EXPECT_FALSE(held(Run(AnAdBreak, 1, 5'000'000)));
  EXPECT_FALSE(held(Run(testing::Playing, 1, 100'000)));
}

TEST_F(ComposeTest, EachCueAsksForFontsInItsOwnTrackLanguage) {
  const auto provider = std::make_shared<testing::FakeSystemFonts>(
      std::vector<penumbra::SystemFont>{});
  const auto fonts = BuildInterfaceFonts(
      nullptr, nullptr, std::make_shared<const SystemFallback>(provider));
  ASSERT_TRUE(fonts.ok());
  const std::vector<umbra::player::TextCue> cues{CaptionCue("漢"),
                                                 CaptionCue("字")};
  const std::vector<std::string> languages{"ja", "ko"};
  layout_ = Compute(testing::Playing, Size{480, 270});
  FrameInput input;
  input.view_model = snapshot_.get();
  input.layout = &layout_;
  input.style = &style_;
  input.shaper = fonts->shaper.get();
  input.catalogue = &catalogue_;
  input.viewport = Size{480, 270};
  input.captions = &cues;
  input.caption_languages = languages;
  input.media_time_us = 500000;
  static_cast<void>(Compose(input));
  for (const auto& request : provider->Requests()) {
    if (request.code_point == U'漢') {
      EXPECT_EQ(request.language, "ja");
    }
    if (request.code_point == U'字') {
      EXPECT_EQ(request.language, "ko");
    }
  }
  EXPECT_EQ(std::ranges::count_if(provider->Requests(),
                                  [](const auto& request) {
                                    return request.code_point == U'漢' ||
                                           request.code_point == U'字';
                                  }),
            2);
}

TEST_F(ComposeTest, MirroredTimelineDrawsFromTheSameEdgeUsedForScrubbing) {
  const DrawList list = Run(testing::Playing, 1, 0, Locale::kPseudoMirrored);
  const ControlLayout* seek = layout_.Find(umbra::ui::ControlId::kSeekBar);
  ASSERT_NE(seek, nullptr);
  std::vector<double> fractions;
  for (const DrawCommand& command : list.Commands()) {
    const auto* box = std::get_if<RoundedRectCommand>(&command);
    if (box != nullptr && box->rect.y == seek->track.y &&
        box->rect.height == seek->track.height &&
        box->rect.width < seek->track.width) {
      EXPECT_FLOAT_EQ(box->rect.Right(), seek->track.Right());
      fractions.push_back(SliderFraction(*seek, box->rect.x));
    }
  }
  ASSERT_EQ(fractions.size(), 2U);
  EXPECT_NEAR(fractions[0], 330.0 / 600, 0.00001);
  EXPECT_NEAR(fractions[1], 228.0 / 600, 0.00001);
}

TEST_F(ComposeTest, PaintsAuthoredRunBackgroundsInsteadOfTheScrim) {
  auto cue = CaptionCue("Boxed");
  cue.runs[0].has_background_color = true;
  cue.runs[0].background_argb = 0xFF336699U;
  const DrawList list = Captions({cue}, 500000);
  const auto* fill = std::get_if<RoundedRectCommand>(list.Commands().data());
  ASSERT_NE(fill, nullptr);
  EXPECT_NEAR(fill->fill.red, 0x33 / 255.0F, 0.001F);
  EXPECT_NEAR(fill->fill.green, 0x66 / 255.0F, 0.001F);
  EXPECT_NEAR(fill->fill.blue, 0x99 / 255.0F, 0.001F);
  EXPECT_FLOAT_EQ(fill->fill.alpha, 1.0F);
  const auto* glyph = std::get_if<GlyphCommand>(&list.Commands()[1]);
  ASSERT_NE(glyph, nullptr);
  EXPECT_GE(fill->rect.x, 0.0F);
  EXPECT_FLOAT_EQ(fill->radius, 0.0F);
}

TEST_F(ComposeTest, KeepsTheScrimWhenOnlySomeRunsHaveABackground) {
  auto cue = CaptionCue("Plain");
  umbra::player::StyledTextRun marked;
  marked.text = " marked";
  marked.has_background_color = true;
  marked.background_argb = 0xFFFF0000U;
  cue.runs.push_back(marked);
  const DrawList list = Captions({cue}, 500000);
  const auto boxes = CaptionBoxes(list);
  ASSERT_EQ(boxes.size(), 2U);
  const auto* scrim = std::get_if<RoundedRectCommand>(list.Commands().data());
  const auto* run = std::get_if<RoundedRectCommand>(&list.Commands()[1]);
  ASSERT_NE(scrim, nullptr);
  ASSERT_NE(run, nullptr);
  EXPECT_GT(scrim->radius, 0.0F);
  EXPECT_FLOAT_EQ(run->fill.red, 1.0F);
  EXPECT_GT(run->rect.x, scrim->rect.x);
}

TEST_F(ComposeTest, ViewerBackgroundPreferencesOverrideAuthoredBackgrounds) {
  auto cue = CaptionCue("Boxed");
  cue.runs[0].has_background_color = true;
  cue.runs[0].background_argb = 0xFF336699U;
  penumbra::CaptionPreferences preferences;
  preferences.background_opacity = 0.5;
  const DrawList list = RunCaptions({cue}, 500000, Size{480, 270}, preferences,
                                    Rect{0, 0, 480, 270});
  EXPECT_EQ(CaptionBoxes(list).size(), 1U);
}

TEST_F(ComposeTest, SkipsTransparentAuthoredBackgrounds) {
  auto cue = CaptionCue("Clear");
  cue.runs[0].has_background_color = true;
  cue.runs[0].background_argb = 0U;
  const DrawList list = Captions({cue}, 500000);
  EXPECT_TRUE(CaptionBoxes(list).empty());
}

umbra::player::TextCue RegionCue(std::string text) {
  auto cue = CaptionCue(std::move(text));
  cue.region = "r";
  cue.has_region_box = true;
  cue.region_x_percent = 10;
  cue.region_y_percent = 20;
  cue.region_width_percent = 50;
  cue.region_height_percent = 25;
  cue.has_region_background = true;
  cue.region_background_argb = 0xFF336699U;
  return cue;
}

umbra::player::TextCue FlowCue(std::string text, double start,
                               umbra::player::CueRegionMode mode) {
  auto cue = CaptionCue(std::move(text));
  cue.start_time = start;
  cue.end_time = 10;
  cue.region = "flow";
  cue.has_region_box = true;
  cue.region_x_percent = 20;
  cue.region_y_percent = 50;
  cue.region_width_percent = 40;
  cue.region_height_percent = 30;
  cue.region_mode = mode;
  return cue;
}

std::vector<Rect> ClipRects(const DrawList& list) {
  std::vector<Rect> clips;
  for (const DrawCommand& command : list.Commands()) {
    if (const auto* clip = std::get_if<PushClipCommand>(&command)) {
      clips.push_back(clip->rect);
    }
  }
  return clips;
}

TEST_F(ComposeTest, StackedRegionCuesFillTheRegionWidthFromTheBottomUp) {
  const auto mode = umbra::player::CueRegionMode::kStacked;
  const DrawList list = Captions(
      {FlowCue("First", 0, mode), FlowCue("Second", 1, mode)}, 2000000);
  const auto clips = ClipRects(list);
  const auto boxes = CaptionBoxes(list);
  ASSERT_EQ(boxes.size(), 2U);
  ASSERT_EQ(clips.size(), 6U);
  const Rect region = clips[0];
  EXPECT_TRUE(std::ranges::all_of(
      clips, [&region](const Rect& clip) { return clip == region; }));
  EXPECT_FLOAT_EQ(region.width / 480, 0.4F);
  EXPECT_FLOAT_EQ(region.height / 270, 0.3F);
  EXPECT_FLOAT_EQ(boxes[0].x, region.x);
  EXPECT_FLOAT_EQ(boxes[0].width, region.width);
  EXPECT_FLOAT_EQ(boxes[1].width, region.width);
  EXPECT_FLOAT_EQ(boxes[1].Bottom(), region.Bottom());
  EXPECT_FLOAT_EQ(boxes[0].Bottom(), boxes[1].y);
}

TEST_F(ComposeTest, RegionCuesStackInStartOrderWhateverTheirInputOrder) {
  const auto mode = umbra::player::CueRegionMode::kStacked;
  const DrawList list = Captions(
      {FlowCue("Second", 1, mode), FlowCue("First", 0, mode)}, 2000000);
  const auto boxes = CaptionBoxes(list);
  ASSERT_EQ(boxes.size(), 2U);
  EXPECT_FLOAT_EQ(boxes[0].Bottom(), ClipRects(list).front().Bottom());
  EXPECT_FLOAT_EQ(boxes[1].Bottom(), boxes[0].y);
}

TEST_F(ComposeTest, ScrollUpRegionRaisesOlderCuesOverTheTransition) {
  const auto mode = umbra::player::CueRegionMode::kScrollUp;
  const std::vector<umbra::player::TextCue> cues = {FlowCue("First", 0, mode),
                                                    FlowCue("Second", 1, mode)};
  const auto settled = CaptionBoxes(Captions(cues, 2000000));
  const auto start = CaptionBoxes(Captions(cues, 1000000));
  const auto middle = CaptionBoxes(Captions(cues, 1216500));
  ASSERT_EQ(settled.size(), 2U);
  ASSERT_EQ(start.size(), 2U);
  ASSERT_EQ(middle.size(), 2U);
  const float height = settled[1].height;
  EXPECT_FLOAT_EQ(start[1].y, settled[1].y);
  EXPECT_FLOAT_EQ(start[0].y, settled[0].y + height);
  EXPECT_NEAR(middle[0].y, settled[0].y + (height / 2), 0.01F);
  EXPECT_FLOAT_EQ(middle[1].y, settled[1].y);
}

TEST_F(ComposeTest, StackedRegionDoesNotAnimateAndClipsOverflow) {
  const auto mode = umbra::player::CueRegionMode::kStacked;
  const std::vector<umbra::player::TextCue> cues(8, FlowCue("Line", 0, mode));
  const DrawList early = Captions(cues, 100000);
  const DrawList later = Captions(cues, 3000000);
  const auto early_boxes = CaptionBoxes(early);
  const auto later_boxes = CaptionBoxes(later);
  ASSERT_EQ(early_boxes.size(), 8U);
  EXPECT_EQ(early_boxes, later_boxes);
  const Rect region = ClipRects(early).front();
  EXPECT_LT(early_boxes.front().y, region.y);
}

TEST_F(ComposeTest, PlacedRegionCuesKeepTheirOwnPlacement) {
  auto cue = FlowCue("Placed", 0, umbra::player::CueRegionMode::kPlaced);
  const DrawList list = Captions({cue}, 500000);
  EXPECT_TRUE(ClipRects(list).empty());
}

TEST_F(ComposeTest, PaintsTheRegionBackgroundBeneathTheCaption) {
  const DrawList list = Captions({RegionCue("Region")}, 500000);
  const auto* fill = std::get_if<RoundedRectCommand>(list.Commands().data());
  ASSERT_NE(fill, nullptr);
  EXPECT_FLOAT_EQ(fill->rect.x, 48.0F);
  EXPECT_FLOAT_EQ(fill->rect.y, 54.0F);
  EXPECT_FLOAT_EQ(fill->rect.width, 240.0F);
  EXPECT_FLOAT_EQ(fill->rect.height, 67.5F);
  EXPECT_FLOAT_EQ(fill->radius, 0.0F);
  EXPECT_NEAR(fill->fill.red, 0x33 / 255.0F, 0.001F);
  EXPECT_NEAR(fill->fill.blue, 0x99 / 255.0F, 0.001F);
  EXPECT_FLOAT_EQ(fill->fill.alpha, 1.0F);
}

TEST_F(ComposeTest, PaintsOneBackgroundForEveryCueInARegion) {
  auto first = RegionCue("First");
  first.region_background_argb = 0x80336699U;
  auto second = RegionCue("Second");
  second.region_background_argb = 0x80336699U;
  const DrawList list = Captions({first, second}, 500000);
  int fills = 0;
  for (const Rect& box : CaptionBoxes(list)) {
    fills += box.width == 240.0F && box.height == 67.5F ? 1 : 0;
  }
  EXPECT_EQ(fills, 1);
}

TEST_F(ComposeTest, PaintsTheBackgroundOfEachTrackThatNamesTheSameRegion) {
  auto first = RegionCue("First");
  auto second = RegionCue("Second");
  second.region_x_percent = 40;
  second.region_background_argb = 0xFF996633U;
  const DrawList list = Captions({first, second}, 500000);
  int fills = 0;
  for (const Rect& box : CaptionBoxes(list)) {
    fills += box.width == 240.0F && box.height == 67.5F ? 1 : 0;
  }
  EXPECT_EQ(fills, 2);
}

TEST_F(ComposeTest, LetsTheViewerWindowPreferenceReplaceTheRegionBackground) {
  penumbra::CaptionPreferences preferences;
  preferences.window_opacity = 0.25;
  const DrawList list =
      RunCaptions({RegionCue("Region")}, 500000, Size{480, 270}, preferences);
  const auto* fill = std::get_if<RoundedRectCommand>(list.Commands().data());
  ASSERT_NE(fill, nullptr);
  EXPECT_FLOAT_EQ(fill->rect.width, 240.0F);
  EXPECT_NEAR(fill->fill.alpha, 0.25F, 0.001F);
}

TEST_F(ComposeTest, SkipsRegionBackgroundsWithoutARegionRectangle) {
  auto cue = RegionCue("Region");
  cue.has_region_box = false;
  EXPECT_TRUE(CaptionBoxes(Captions({cue}, 500000)).size() <= 1U);
  auto clear = RegionCue("Region");
  clear.has_region_background = false;
  const auto boxes = CaptionBoxes(Captions({clear}, 500000));
  for (const Rect& box : boxes) {
    EXPECT_NE(box.width, 240.0F);
  }
}

TEST_F(ComposeTest, KeepsTheRegionBackgroundWithItsCueWhenTheControlsMoveIt) {
  auto cue = RegionCue("Region");
  cue.snap_to_lines = false;
  cue.line_auto = false;
  cue.line = 95;
  cue.line_alignment = "end";
  const Rect video{0, 0, 480, 270};
  const auto quiet = RunCaptions({cue}, 500000, Size{480, 270}, {}, video, 0);
  CaptionLayoutOptions layout;
  layout.avoid_controls = true;
  const auto busy =
      RunCaptions({cue}, 500000, Size{480, 270}, {}, video, 1.0F, layout);
  const auto* quiet_fill =
      std::get_if<RoundedRectCommand>(quiet.Commands().data());
  const auto* busy_fill =
      std::get_if<RoundedRectCommand>(busy.Commands().data());
  ASSERT_NE(quiet_fill, nullptr);
  ASSERT_NE(busy_fill, nullptr);
  const auto quiet_boxes = CaptionBoxes(quiet);
  const auto busy_boxes = CaptionBoxes(busy);
  ASSERT_GE(quiet_boxes.size(), 2U);
  ASSERT_GE(busy_boxes.size(), 2U);
  EXPECT_LT(busy_boxes[1].y, quiet_boxes[1].y);
  EXPECT_FLOAT_EQ(busy_fill->rect.y - quiet_fill->rect.y,
                  busy_boxes[1].y - quiet_boxes[1].y);
}

float CaptionBoxHeight(const DrawList& list) {
  const auto boxes = CaptionBoxes(list);
  return boxes.empty() ? 0.0F : boxes.front().height;
}

TEST_F(ComposeTest, SpacesLinesByTheAuthoredLineHeight) {
  auto cue = CaptionCue("One\nTwo");
  cue.font_size_basis_height = 100.0;
  const Rect video{0, 0, 480, 200};
  cue.line_height = 10.0;
  const float short_pitch =
      CaptionBoxHeight(RunCaptions({cue}, 500000, Size{480, 270}, {}, video));
  cue.line_height = 20.0;
  const float long_pitch =
      CaptionBoxHeight(RunCaptions({cue}, 500000, Size{480, 270}, {}, video));
  EXPECT_FLOAT_EQ(long_pitch - short_pitch, 40.0F);
  cue.font_size_basis_height = 0.0;
  const float ignored =
      CaptionBoxHeight(RunCaptions({cue}, 500000, Size{480, 270}, {}, video));
  cue.line_height = 0.0;
  EXPECT_FLOAT_EQ(ignored, CaptionBoxHeight(RunCaptions(
                               {cue}, 500000, Size{480, 270}, {}, video)));
}

TEST_F(ComposeTest, UnderlineClearanceDoesNotWidenTheAuthoredLineHeight) {
  auto cue = CaptionCue("One\nTwo");
  cue.font_size_basis_height = 100.0;
  cue.line_height = 10.0;
  const Rect video{0, 0, 480, 200};
  const float plain =
      CaptionBoxHeight(RunCaptions({cue}, 500000, Size{480, 270}, {}, video));
  cue.runs[0].underline = true;
  EXPECT_FLOAT_EQ(
      CaptionBoxHeight(RunCaptions({cue}, 500000, Size{480, 270}, {}, video)),
      plain);
}

std::vector<GlyphCommand> GlyphCommands(const DrawList& list) {
  std::vector<GlyphCommand> glyphs;
  for (const DrawCommand& command : list.Commands()) {
    if (const auto* glyph = std::get_if<GlyphCommand>(&command)) {
      glyphs.push_back(*glyph);
    }
  }
  return glyphs;
}

umbra::player::TextCue VerticalCue(std::string text, bool growing_right) {
  auto cue = CaptionCue(std::move(text));
  cue.vertical = true;
  cue.vertical_growing_right = growing_right;
  return cue;
}

TEST_F(ComposeTest, VerticalImscExtentSetsTheInlineExtent) {
  auto document = umbra::text::ParseTtml(
      "<tt><head><layout><region xml:id='r' tts:origin='5% 5%' "
      "tts:extent='90% 5%' tts:writingMode='tbrl'/></layout></head>"
      "<body region='r'><p dur='1s'>Several words fit on one line</p>"
      "</body></tt>");
  ASSERT_TRUE(document.ok()) << document.status();
  auto& cues = document->text_cues;
  ASSERT_EQ(cues.size(), 1U);
  ASSERT_TRUE(cues.front().vertical);
  ASSERT_DOUBLE_EQ(cues.front().size, 5.0);
  const auto actual = CaptionBoxes(Captions(cues, 500000));
  cues.front().size = 100;
  const auto baseline = CaptionBoxes(Captions(cues, 500000));
  ASSERT_EQ(actual.size(), 1U);
  ASSERT_EQ(baseline.size(), 1U);
  EXPECT_LT(actual.front().height, baseline.front().height);
  EXPECT_LE(actual.front().height, (270.0F * 0.05F) + 0.01F);
}

TEST_F(ComposeTest, VerticalWebVttSizeSetsTheDesktopWrapHeight) {
  auto narrow = VerticalCue("Several words fit on one line", false);
  narrow.size = 20;
  auto full = narrow;
  full.size = 100;
  const auto narrow_boxes = CaptionBoxes(Captions({narrow}, 500000));
  const auto full_boxes = CaptionBoxes(Captions({full}, 500000));
  ASSERT_EQ(narrow_boxes.size(), 1U);
  ASSERT_EQ(full_boxes.size(), 1U);
  EXPECT_LT(narrow_boxes.front().height, full_boxes.front().height);
  EXPECT_GT(narrow_boxes.front().width, full_boxes.front().width);
}

TEST_F(ComposeTest, VerticalLatinTextRunsDownTheColumnSideways) {
  const auto glyphs =
      GlyphCommands(Captions({VerticalCue("abc", false)}, 500000));
  ASSERT_EQ(glyphs.size(), 3U);
  for (std::size_t index = 0; index < glyphs.size(); ++index) {
    EXPECT_TRUE(glyphs[index].style.sideways);
    EXPECT_FLOAT_EQ(glyphs[index].origin.x, glyphs.front().origin.x);
    if (index > 0) {
      EXPECT_GT(glyphs[index].origin.y, glyphs[index - 1].origin.y);
    }
  }
}

TEST_F(ComposeTest, HorizontalCuesNeverUseSidewaysGlyphs) {
  for (const GlyphCommand& glyph :
       GlyphCommands(Captions({CaptionCue("abc")}, 500000))) {
    EXPECT_FALSE(glyph.style.sideways);
  }
}

TEST_F(ComposeTest, VerticalCjkTextIsUprightAndAdvancesDownTheColumn) {
  const auto glyphs = GlyphCommands(Captions(
      {VerticalCue("\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E", false)}, 500000));
  ASSERT_EQ(glyphs.size(), 3U);
  const float pitch = glyphs[1].origin.y - glyphs[0].origin.y;
  EXPECT_GT(pitch, 0.0F);
  for (std::size_t index = 0; index < glyphs.size(); ++index) {
    EXPECT_FALSE(glyphs[index].style.sideways);
    EXPECT_FLOAT_EQ(glyphs[index].origin.x, glyphs.front().origin.x);
  }
  EXPECT_NEAR(glyphs[2].origin.y - glyphs[1].origin.y, pitch, 0.001F);
}

TEST_F(ComposeTest, VerticalMixedTextSwitchesOrientationPerRun) {
  const auto glyphs = GlyphCommands(Captions({VerticalCue("a\xE6\x97\xA5"
                                                          "b",
                                                          false)},
                                             500000));
  ASSERT_EQ(glyphs.size(), 3U);
  EXPECT_TRUE(glyphs[0].style.sideways);
  EXPECT_FALSE(glyphs[1].style.sideways);
  EXPECT_TRUE(glyphs[2].style.sideways);
  EXPECT_GT(glyphs[1].origin.y, glyphs[0].origin.y);
  EXPECT_GT(glyphs[2].origin.y, glyphs[1].origin.y);
}

TEST_F(ComposeTest, VerticalRightToLeftCuesStackColumnsFromTheRight) {
  auto cue = VerticalCue("a\nb", false);
  cue.alignment = "start";
  const auto glyphs = GlyphCommands(Captions({cue}, 500000));
  ASSERT_EQ(glyphs.size(), 2U);
  EXPECT_GT(glyphs[0].origin.x, glyphs[1].origin.x);
  EXPECT_FLOAT_EQ(glyphs[0].origin.y, glyphs[1].origin.y);
}

TEST_F(ComposeTest, VerticalLeftToRightCuesStackColumnsFromTheLeft) {
  const auto glyphs =
      GlyphCommands(Captions({VerticalCue("a\nb", true)}, 500000));
  ASSERT_EQ(glyphs.size(), 2U);
  EXPECT_LT(glyphs[0].origin.x, glyphs[1].origin.x);
}

TEST_F(ComposeTest, VerticalBoxIsAsTallAsTheColumnAndAsWideAsTheColumns) {
  const auto one =
      CaptionBoxes(Captions({VerticalCue("abcdef", false)}, 500000));
  const auto two =
      CaptionBoxes(Captions({VerticalCue("abcdef\nabcdef", false)}, 500000));
  ASSERT_EQ(one.size(), 1U);
  ASSERT_EQ(two.size(), 1U);
  EXPECT_GT(one.front().height, one.front().width);
  EXPECT_FLOAT_EQ(two.front().height, one.front().height);
  EXPECT_GT(two.front().width, one.front().width);
}

TEST_F(ComposeTest, VerticalUnderlineIsAThinBarAlongTheRun) {
  auto cue = VerticalCue("abc", false);
  cue.runs[0].underline = true;
  const DrawList list = Captions({cue}, 500000);
  const auto plain =
      CaptionBoxes(Captions({VerticalCue("abc", false)}, 500000));
  const auto boxes = CaptionBoxes(list);
  ASSERT_EQ(boxes.size(), plain.size() + 1);
  const Rect& bar = boxes.back();
  EXPECT_GT(bar.height, bar.width * 3);
  EXPECT_FLOAT_EQ(boxes.front().height, plain.front().height);
}

TEST_F(ComposeTest, VerticalRunBackgroundsCoverTheRunAlongTheColumn) {
  auto cue = VerticalCue("abc", false);
  cue.runs[0].has_background_color = true;
  cue.runs[0].background_argb = 0xFF204060;
  const auto boxes = CaptionBoxes(Captions({cue}, 500000));
  ASSERT_FALSE(boxes.empty());
  EXPECT_GT(boxes.back().height, boxes.back().width);
}

TEST_F(ComposeTest, ExplicitFamilyPreferenceOverridesTheAttachedAuthorFont) {
  const CaptionFonts fonts(InterAttachment());
  auto cue = CaptionCue("A");
  cue.ass_placement = umbra::player::AssCuePlacement::kAligned;
  cue.runs.front().font_family = "Inter";
  penumbra::CaptionPreferences preferences;
  const auto render = [&] {
    return RunCaptions({cue}, 500000, Size{480, 270}, preferences, {}, 0, {},
                       &fonts);
  };
  const auto attached = render();
  ASSERT_EQ(attached.Size(), 2U);
  EXPECT_NE(std::get<GlyphCommand>(attached.Commands().back()).face_id, 0U);
  preferences.font_family = penumbra::CaptionFontFamily::kMonospaceSans;
  const auto preferred = render();
  ASSERT_EQ(preferred.Size(), 2U);
  EXPECT_EQ(std::get<GlyphCommand>(preferred.Commands().back()).face_id, 0U);
}

TEST_F(ComposeTest,
       PausedFramesDistinguishFontSnapshotsWithEqualGlyphCommands) {
  const CaptionFonts first(InterAttachment());
  const CaptionFonts replacement(InterAttachment());
  auto cue = CaptionCue("A");
  cue.ass_placement = umbra::player::AssCuePlacement::kAligned;
  cue.runs.front().font_family = "Inter";
  const auto frame = [&](const CaptionFonts& fonts) {
    return RunCaptions({cue}, 500000, Size{480, 270}, {}, {}, 0, {}, &fonts);
  };
  const auto original = frame(first);
  const auto next = frame(replacement);
  ASSERT_EQ(original.Commands(), next.Commands());
  ASSERT_NE(std::get<GlyphCommand>(original.Commands().back()).face_id, 0U);
  EXPECT_NE(original, next);
  EXPECT_EQ(next, frame(replacement));
}

TEST_F(ComposeTest, ChecksAttachedRunLengthBeforeSplittingCaptionLines) {
  const CaptionFonts fonts(InterAttachment());
  auto cue = CaptionCue(std::string(2048, 'A') + '\n' + std::string(2048, 'B'));
  cue.ass_placement = umbra::player::AssCuePlacement::kAligned;
  cue.runs.front().font_family = "Inter";
  const auto list =
      RunCaptions({cue}, 500000, Size{480, 270}, {}, {}, 0, {}, &fonts);
  std::size_t glyphs = 0;
  for (const auto& command : list.Commands()) {
    if (const auto* glyph = std::get_if<GlyphCommand>(&command)) {
      ASSERT_EQ(glyph->face_id, 0U);
      ++glyphs;
    }
  }
  EXPECT_EQ(glyphs, 4096U);
}

std::shared_ptr<const umbra::player::BitmapCue> TestBitmap(
    std::uint32_t width, std::uint32_t height, bool has_region = false,
    double x = 0, double y = 0, double region_width = 100,
    double region_height = 100) {
  auto cue = std::make_shared<umbra::player::BitmapCue>();
  cue->id = 1;
  cue->start_time = 0;
  cue->end_time = 1;
  cue->width = width;
  cue->height = height;
  cue->rgba.assign(static_cast<std::size_t>(width) * height * 4, 200);
  cue->has_region = has_region;
  cue->region_x_percent = x;
  cue->region_y_percent = y;
  cue->region_width_percent = region_width;
  cue->region_height_percent = region_height;
  return cue;
}

std::vector<ImageCommand> ImagesOf(const DrawList& list) {
  std::vector<ImageCommand> images;
  for (const DrawCommand& command : list.Commands()) {
    if (const auto* image = std::get_if<ImageCommand>(&command)) {
      images.push_back(*image);
    }
  }
  return images;
}

TEST_F(ComposeTest, ScalesABitmapCueIntoItsRegionKeepingTheAspectRatio) {
  const std::vector<std::shared_ptr<const umbra::player::BitmapCue>> bitmaps = {
      TestBitmap(160, 48, true, 25, 62, 50, 20)};
  const DrawList list = RunBitmaps(bitmaps, 500000, Size{480, 270});
  const auto images = ImagesOf(list);
  ASSERT_EQ(images.size(), 1U);
  EXPECT_NEAR(images[0].rect.x, 150.0F, 0.01F);
  EXPECT_NEAR(images[0].rect.y, 167.4F, 0.01F);
  EXPECT_NEAR(images[0].rect.width, 180.0F, 0.01F);
  EXPECT_NEAR(images[0].rect.height, 54.0F, 0.01F);
  EXPECT_EQ(images[0].image, bitmaps[0]);
}

TEST_F(ComposeTest, PlacesARegionlessBitmapCueAtTheBottomCentre) {
  const std::vector<std::shared_ptr<const umbra::player::BitmapCue>> bitmaps = {
      TestBitmap(160, 48)};
  const auto images = ImagesOf(RunBitmaps(bitmaps, 500000, Size{480, 270}));
  ASSERT_EQ(images.size(), 1U);
  EXPECT_NEAR(images[0].rect.x, 160.0F, 0.01F);
  EXPECT_NEAR(images[0].rect.y, 222.0F, 0.01F);
  EXPECT_NEAR(images[0].rect.width, 160.0F, 0.01F);
  EXPECT_NEAR(images[0].rect.height, 48.0F, 0.01F);
}

TEST_F(ComposeTest, ScalesAWideRegionlessBitmapCueDownToTheSafeArea) {
  const std::vector<std::shared_ptr<const umbra::player::BitmapCue>> bitmaps = {
      TestBitmap(1000, 100)};
  CaptionLayoutOptions layout;
  layout.safe_area_percent = 80;
  const auto images =
      ImagesOf(RunBitmaps(bitmaps, 500000, Size{480, 270}, Rect{}, 0, layout));
  ASSERT_EQ(images.size(), 1U);
  EXPECT_NEAR(images[0].rect.width, 384.0F, 0.01F);
  EXPECT_NEAR(images[0].rect.height, 38.4F, 0.01F);
  EXPECT_NEAR(images[0].rect.x, 48.0F, 0.01F);
  EXPECT_NEAR(images[0].rect.Bottom(), 270.0F - 27.0F, 0.01F);
}

TEST_F(ComposeTest, KeepsABitmapCueInsideTheSafeArea) {
  const std::vector<std::shared_ptr<const umbra::player::BitmapCue>> bitmaps = {
      TestBitmap(100, 50, true, 90, 92, 10, 8)};
  CaptionLayoutOptions layout;
  layout.safe_area_percent = 80;
  const auto images =
      ImagesOf(RunBitmaps(bitmaps, 500000, Size{480, 270}, Rect{}, 0, layout));
  ASSERT_EQ(images.size(), 1U);
  EXPECT_LE(images[0].rect.Right(), 480.0F - 48.0F + 0.01F);
  EXPECT_LE(images[0].rect.Bottom(), 270.0F - 27.0F + 0.01F);
}

TEST_F(ComposeTest, LiftsABitmapCueAboveTheControlsWhileTheyAreVisible) {
  const std::vector<std::shared_ptr<const umbra::player::BitmapCue>> bitmaps = {
      TestBitmap(160, 48)};
  const auto hidden = ImagesOf(RunBitmaps(bitmaps, 500000, Size{480, 270}));
  const auto shown =
      ImagesOf(RunBitmaps(bitmaps, 500000, Size{480, 270}, Rect{}, 1.0F));
  ASSERT_EQ(hidden.size(), 1U);
  ASSERT_EQ(shown.size(), 1U);
  EXPECT_GT(hidden[0].rect.Bottom(), layout_.band.y);
  EXPECT_LE(shown[0].rect.Bottom(), layout_.band.y + 0.01F);
  CaptionLayoutOptions ignore;
  ignore.avoid_controls = false;
  const auto unavoided = ImagesOf(
      RunBitmaps(bitmaps, 500000, Size{480, 270}, Rect{}, 1.0F, ignore));
  ASSERT_EQ(unavoided.size(), 1U);
  EXPECT_NEAR(unavoided[0].rect.Bottom(), hidden[0].rect.Bottom(), 0.01F);
}

TEST_F(ComposeTest, UsesTheVideoRectangleAsTheRegionContainer) {
  const std::vector<std::shared_ptr<const umbra::player::BitmapCue>> bitmaps = {
      TestBitmap(100, 50, true, 0, 0, 50, 50)};
  const auto images = ImagesOf(
      RunBitmaps(bitmaps, 500000, Size{480, 270}, Rect{40, 30, 400, 200}));
  ASSERT_EQ(images.size(), 1U);
  EXPECT_NEAR(images[0].rect.x, 40.0F, 0.01F);
  EXPECT_NEAR(images[0].rect.width, 200.0F, 0.01F);
  EXPECT_NEAR(images[0].rect.height, 100.0F, 0.01F);
}

TEST_F(ComposeTest, ClipsBitmapCuesToTheViewportAndDropsThemAfterTheyEnd) {
  const std::vector<std::shared_ptr<const umbra::player::BitmapCue>> bitmaps = {
      TestBitmap(160, 48, true, 80, 90, 40, 20)};
  const DrawList active = RunBitmaps(bitmaps, 500000, Size{480, 270});
  ASSERT_EQ(active.Size(), 3U);
  const auto* push = std::get_if<PushClipCommand>(&active.Commands().front());
  ASSERT_NE(push, nullptr);
  EXPECT_EQ(push->rect, (Rect{0, 0, 480, 270}));
  EXPECT_TRUE(std::holds_alternative<PopClipCommand>(active.Commands()[2]));
  EXPECT_TRUE(RunBitmaps(bitmaps, 1000000, Size{480, 270}).Empty());
  EXPECT_TRUE(RunBitmaps(bitmaps, -1, Size{480, 270}).Empty());
}

TEST_F(ComposeTest, HidesBitmapCuesWhenCaptionsAreDisabled) {
  const std::vector<std::shared_ptr<const umbra::player::BitmapCue>> bitmaps = {
      TestBitmap(160, 48)};
  penumbra::CaptionPreferences preferences;
  preferences.enabled = false;
  EXPECT_TRUE(
      RunBitmaps(bitmaps, 500000, Size{480, 270}, Rect{}, 0, {}, preferences)
          .Empty());
}

TEST_F(ComposeTest, SkipsBitmapCuesThatCannotBeDrawn) {
  const std::vector<std::shared_ptr<const umbra::player::BitmapCue>> bitmaps = {
      nullptr, TestBitmap(0, 0)};
  EXPECT_TRUE(RunBitmaps(bitmaps, 500000, Size{480, 270}).Empty());
}

TEST_F(ComposeTest, RendersParsedAssPositionAndFade) {
  const auto parsed = umbra::player::AssParser::Parse(
      "[Script Info]\nPlayResX: 480\nPlayResY: 270\n"
      "[Events]\nFormat: Start,End,Text\n"
      "Dialogue: 0:00:01.00,0:00:03.00,"
      "{\\pos(120,135)\\an5\\fad(1000,1000)}Hi\n");
  ASSERT_EQ(parsed.cues.size(), 1U);
  const DrawList half = Captions(parsed.cues, 1500000);
  ASSERT_GE(half.Size(), 2U);
  const auto* box = std::get_if<RoundedRectCommand>(half.Commands().data());
  const auto* glyph = std::get_if<GlyphCommand>(&half.Commands()[1]);
  ASSERT_NE(box, nullptr);
  ASSERT_NE(glyph, nullptr);
  EXPECT_NEAR(box->rect.Centre().x, 120.0F, 0.001F);
  EXPECT_NEAR(box->rect.Centre().y, 135.0F, 0.001F);
  EXPECT_NEAR(glyph->color.alpha, 0.5F, 0.001F);
  const DrawList full = Captions(parsed.cues, 2000000);
  const auto* full_box =
      std::get_if<RoundedRectCommand>(full.Commands().data());
  const auto* full_glyph = std::get_if<GlyphCommand>(&full.Commands()[1]);
  ASSERT_NE(full_box, nullptr);
  ASSERT_NE(full_glyph, nullptr);
  EXPECT_NEAR(box->fill.alpha * 2, full_box->fill.alpha, 0.001F);
  EXPECT_NEAR(full_glyph->color.alpha, 1.0F, 0.001F);
  EXPECT_EQ(Captions(parsed.cues, 2500000), half);
  const DrawList start = Captions(parsed.cues, 1000000);
  const auto* start_glyph = std::get_if<GlyphCommand>(&start.Commands()[1]);
  ASSERT_NE(start_glyph, nullptr);
  EXPECT_FLOAT_EQ(start_glyph->color.alpha, 0.0F);
  EXPECT_TRUE(Captions(parsed.cues, 3000000).Empty());
}

TEST_F(ComposeTest, OverlappingFadesMultiplyRunAlpha) {
  const auto parsed = umbra::player::AssParser::Parse(
      "[Events]\nFormat: Start,End,Text\n"
      "Dialogue: 0:00:00.00,0:00:02.00,{\\fad(2000,2000)}A\n");
  ASSERT_EQ(parsed.cues.size(), 1U);
  auto cues = parsed.cues;
  cues[0].runs[0].has_foreground_color = true;
  cues[0].runs[0].foreground_argb = 0x80FFFFFF;
  const DrawList result = Captions(cues, 500000);
  const auto* glyph = std::get_if<GlyphCommand>(&result.Commands()[1]);
  ASSERT_NE(glyph, nullptr);
  EXPECT_NEAR(glyph->color.alpha, (128.0F / 255.0F) * 0.25F, 0.001F);
}

TEST_F(ComposeTest, AssUnderlineStopsAtOverrideAndFollowsTextColourAndFade) {
  const auto parsed = umbra::player::AssParser::Parse(
      "[Events]\nFormat: Start,End,Text\n"
      "Dialogue: 0:00:00.00,0:00:02.00,"
      "{\\fad(1000,0)\\u1}A{\\u0}B\n");
  ASSERT_EQ(parsed.cues.size(), 1U);
  const DrawList list = Captions(parsed.cues, 500000);
  ASSERT_EQ(list.Size(), 4U);
  const auto* underline = std::get_if<RoundedRectCommand>(&list.Commands()[1]);
  const auto* first = std::get_if<GlyphCommand>(&list.Commands()[2]);
  const auto* second = std::get_if<GlyphCommand>(&list.Commands()[3]);
  ASSERT_NE(underline, nullptr);
  ASSERT_NE(first, nullptr);
  ASSERT_NE(second, nullptr);
  EXPECT_GT(underline->rect.y, first->origin.y);
  EXPECT_GT(underline->rect.height, 0);
  EXPECT_FLOAT_EQ(underline->rect.x, first->origin.x);
  EXPECT_FLOAT_EQ(underline->rect.Right(), second->origin.x);
  EXPECT_EQ(underline->fill, first->color);
  EXPECT_FLOAT_EQ(underline->fill.alpha, 0.5F);
}

TEST_F(ComposeTest, BoldAndItalicRunsDrawWithSyntheticStyles) {
  const auto parsed = umbra::player::AssParser::Parse(
      "[Events]\nFormat: Start,End,Text\n"
      "Dialogue: 0:00:00.00,0:00:02.00,"
      "A{\\b1}B{\\b0\\i1}C{\\b1}D{\\r}E\n");
  ASSERT_EQ(parsed.cues.size(), 1U);
  const DrawList list = Captions(parsed.cues, 500000);
  std::vector<GlyphStyle> styles;
  for (const DrawCommand& command : list.Commands()) {
    if (const auto* glyph = std::get_if<GlyphCommand>(&command)) {
      styles.push_back(glyph->style);
    }
  }
  ASSERT_EQ(styles.size(), 5U);
  EXPECT_EQ(styles[0], (GlyphStyle{.bold = false, .italic = false}));
  EXPECT_EQ(styles[1], (GlyphStyle{.bold = true, .italic = false}));
  EXPECT_EQ(styles[2], (GlyphStyle{.bold = false, .italic = true}));
  EXPECT_EQ(styles[3], (GlyphStyle{.bold = true, .italic = true}));
  EXPECT_EQ(styles[4], (GlyphStyle{.bold = false, .italic = false}));
}

TEST_F(ComposeTest, RendersAssLinesAndKeepsPositionedCuesOverlapping) {
  const auto parsed = umbra::player::AssParser::Parse(
      "[Script Info]\nPlayResX: 480\nPlayResY: 270\n"
      "[Events]\nFormat: Start,End,Text\n"
      "Dialogue: 0:00:00.00,0:00:02.00,"
      "{\\an7\\pos(100,80)}A\\NB\n"
      "Dialogue: 0:00:00.00,0:00:02.00,"
      "{\\an7\\pos(100,80)}C\n");
  ASSERT_EQ(parsed.cues.size(), 2U);
  const DrawList list = Captions(parsed.cues, 1000000);
  ASSERT_EQ(list.Size(), 5U);
  const auto* first = std::get_if<RoundedRectCommand>(list.Commands().data());
  const auto* second = std::get_if<RoundedRectCommand>(&list.Commands()[1]);
  const auto* first_glyph = std::get_if<GlyphCommand>(&list.Commands()[2]);
  const auto* second_glyph = std::get_if<GlyphCommand>(&list.Commands()[3]);
  const auto* third_glyph = std::get_if<GlyphCommand>(&list.Commands()[4]);
  ASSERT_NE(first, nullptr);
  ASSERT_NE(second, nullptr);
  ASSERT_NE(first_glyph, nullptr);
  ASSERT_NE(second_glyph, nullptr);
  ASSERT_NE(third_glyph, nullptr);
  EXPECT_FLOAT_EQ(first->rect.x, 100.0F);
  EXPECT_FLOAT_EQ(first->rect.y, 80.0F);
  EXPECT_FLOAT_EQ(second->rect.x, 100.0F);
  EXPECT_FLOAT_EQ(second->rect.y, 80.0F);
  EXPECT_GT(second_glyph->origin.y, first_glyph->origin.y);
  EXPECT_FLOAT_EQ(third_glyph->origin.y, first_glyph->origin.y);
}

TEST_F(ComposeTest, PositionedCaptionsFollowTheFittedVideoRectangle) {
  const auto parsed = umbra::player::AssParser::Parse(
      "[Script Info]\nPlayResX: 100\nPlayResY: 100\n"
      "[Events]\nFormat: Start,End,Text\n"
      "Dialogue: 0:00:00.00,0:00:02.00,{\\an5\\pos(50,50)}A\n"
      "Dialogue: 0:00:00.00,0:00:02.00,{\\an7\\pos(0,0)}B\n");
  ASSERT_EQ(parsed.cues.size(), 2U);
  const DrawList full =
      RunCaptions(parsed.cues, 1000000, Size{480, 270}, {}, Rect{});
  const Rect video{60, 0, 360, 270};
  const DrawList fitted =
      RunCaptions(parsed.cues, 1000000, Size{480, 270}, {}, video);
  ASSERT_EQ(fitted.Size(), full.Size());
  const auto* centre =
      std::get_if<RoundedRectCommand>(fitted.Commands().data());
  const auto* corner = std::get_if<RoundedRectCommand>(&fitted.Commands()[1]);
  ASSERT_NE(centre, nullptr);
  ASSERT_NE(corner, nullptr);
  EXPECT_NEAR(centre->rect.Centre().x, video.Centre().x, 0.5F);
  EXPECT_NEAR(centre->rect.Centre().y, video.Centre().y, 0.5F);
  EXPECT_NEAR(corner->rect.x, video.x, 0.5F);
  EXPECT_NEAR(corner->rect.y, video.y, 0.5F);
  EXPECT_NE(fitted, full);
}

TEST_F(ComposeTest, WebVttCaptionsStayOnTheWindowViewport) {
  const auto webvtt = umbra::player::WebVttParser::Parse(
      "WEBVTT\n\n00:00.000 --> 00:02.000\nV\n");
  ASSERT_EQ(webvtt.cues.size(), 1U);
  EXPECT_EQ(RunCaptions(webvtt.cues, 1000000, Size{480, 270}, {},
                        Rect{60, 0, 360, 270}),
            Captions(webvtt.cues, 1000000));
}

float FirstGlyphSize(const DrawList& list) {
  for (const DrawCommand& command : list.Commands()) {
    if (const auto* glyph = std::get_if<GlyphCommand>(&command)) {
      return glyph->font_size;
    }
  }
  return 0.0F;
}

constexpr std::string_view kStyledAss =
    "[Script Info]\nPlayResX: 640\nPlayResY: 360\n"
    "[V4+ Styles]\nFormat: Name, Fontsize\nStyle: Main,20\n"
    "[Events]\nFormat: Start,End,Style,Text\n"
    "Dialogue: 0:00:00.00,0:00:02.00,Main,{\\an7}Scaled\n";

TEST_F(ComposeTest, ScalesAssFontSizeFromScriptUnitsToTheVideoRectangle) {
  const auto parsed = umbra::player::AssParser::Parse(kStyledAss);
  ASSERT_EQ(parsed.cues.size(), 1U);
  const float same = FirstGlyphSize(RunCaptions(
      parsed.cues, 1000000, Size{480, 270}, {}, Rect{0, 0, 480, 360}));
  EXPECT_FLOAT_EQ(same, 20.0F);
  const float doubled = FirstGlyphSize(RunCaptions(
      parsed.cues, 1000000, Size{480, 270}, {}, Rect{0, 0, 480, 720}));
  EXPECT_FLOAT_EQ(doubled, 40.0F);
  const float letterboxed = FirstGlyphSize(RunCaptions(
      parsed.cues, 1000000, Size{480, 270}, {}, Rect{0, 70, 480, 180}));
  EXPECT_FLOAT_EQ(letterboxed, 10.0F);
}

TEST_F(ComposeTest, ScalesAssFontSizeFromTheWindowBeforeTheFirstFrame) {
  const auto parsed = umbra::player::AssParser::Parse(kStyledAss);
  ASSERT_EQ(parsed.cues.size(), 1U);
  EXPECT_FLOAT_EQ(FirstGlyphSize(Captions(parsed.cues, 1000000)), 15.0F);
}

TEST_F(ComposeTest, AppliesTheCaptionSizePreferenceOnTopOfAssScaling) {
  const auto parsed = umbra::player::AssParser::Parse(kStyledAss);
  ASSERT_EQ(parsed.cues.size(), 1U);
  penumbra::CaptionPreferences preferences;
  preferences.font_size_scale = 2.0;
  EXPECT_FLOAT_EQ(
      FirstGlyphSize(RunCaptions(parsed.cues, 1000000, Size{480, 270},
                                 preferences, Rect{0, 0, 480, 720})),
      80.0F);
}

TEST_F(ComposeTest, LeavesNonAssRunSizesInRendererPixels) {
  auto cue = CaptionCue("Plain");
  cue.runs[0].font_size = 20.0;
  EXPECT_FLOAT_EQ(FirstGlyphSize(RunCaptions({cue}, 500000, Size{480, 270}, {},
                                             Rect{0, 0, 480, 720})),
                  20.0F);
}

TEST_F(ComposeTest, ScalesFrameRelativeRunSizesByTheVideoRectangleHeight) {
  auto cue = CaptionCue("Framed");
  cue.runs[0].font_size = 5.0;
  cue.font_size_basis_height = 100.0;
  EXPECT_FLOAT_EQ(FirstGlyphSize(RunCaptions({cue}, 500000, Size{480, 270}, {},
                                             Rect{0, 0, 480, 400})),
                  20.0F);
  EXPECT_FLOAT_EQ(FirstGlyphSize(RunCaptions({cue}, 500000, Size{480, 270}, {},
                                             Rect{0, 70, 480, 200})),
                  10.0F);
  cue.font_size_basis_height = 0.0;
  EXPECT_FLOAT_EQ(FirstGlyphSize(RunCaptions({cue}, 500000, Size{480, 270}, {},
                                             Rect{0, 0, 480, 400})),
                  5.0F);
}

TEST_F(ComposeTest, IgnoresAnAssCueWithoutAScriptHeight) {
  auto parsed = umbra::player::AssParser::Parse(kStyledAss);
  ASSERT_EQ(parsed.cues.size(), 1U);
  parsed.cues[0].ass_script_height = 0.0;
  EXPECT_FLOAT_EQ(
      FirstGlyphSize(RunCaptions(parsed.cues, 1000000, Size{480, 270}, {},
                                 Rect{0, 0, 480, 720})),
      20.0F);
}

TEST_F(ComposeTest, ClipsAssGlyphsThatOverflowTheVideoRectangle) {
  const auto parsed = umbra::player::AssParser::Parse(
      "[Events]\nFormat: Start,End,Text\n"
      "Dialogue: 0:00:00.00,0:00:02.00,{\\an7}Wide caption\\NSecond line\n");
  ASSERT_EQ(parsed.cues.size(), 1U);
  const Rect video{200, 100, 35, 30};
  const DrawList list =
      RunCaptions(parsed.cues, 1000000, Size{480, 270}, {}, video);
  ASSERT_GE(list.Size(), 4U);
  const auto* clip = std::get_if<PushClipCommand>(&list.Commands()[1]);
  ASSERT_NE(clip, nullptr);
  EXPECT_EQ(clip->rect, video);
  EXPECT_TRUE(std::holds_alternative<PopClipCommand>(list.Commands().back()));
}

TEST_F(ComposeTest, PlacesPercentageWebVttCuesByLineAndPosition) {
  const auto webvtt = umbra::player::WebVttParser::Parse(
      "WEBVTT\n\n00:00.000 --> 00:02.000 "
      "line:30% position:25% size:80%\nV\n");
  ASSERT_EQ(webvtt.cues.size(), 1U);
  ASSERT_FALSE(webvtt.cues[0].snap_to_lines);
  const DrawList list = Captions(webvtt.cues, 1000000);
  const auto* box = std::get_if<RoundedRectCommand>(list.Commands().data());
  ASSERT_NE(box, nullptr);
  EXPECT_FLOAT_EQ(box->rect.y, 81.0F);
  EXPECT_NEAR(box->rect.Centre().x, 120.0F, 0.001F);
  const auto ass = umbra::player::AssParser::Parse(
      "[Events]\nFormat: Start,End,Text\n"
      "Dialogue: 0:00:00.00,0:00:02.00,{\\an7}A\n");
  ASSERT_EQ(ass.cues.size(), 1U);
  const std::vector cues = {ass.cues[0], webvtt.cues[0]};
  const DrawList mixed = Captions(cues, 1000000);
  ASSERT_EQ(mixed.Size(), 4U);
  const auto* second = std::get_if<RoundedRectCommand>(&mixed.Commands()[1]);
  ASSERT_NE(second, nullptr);
  EXPECT_EQ(second->rect, box->rect);
}

TEST_F(ComposeTest, PlacesSnappedWebVttLinesFromTheTopAndBottom) {
  const auto webvtt = umbra::player::WebVttParser::Parse(
      "WEBVTT\n\n00:00.000 --> 00:02.000 line:0\nTop\n\n"
      "00:00.000 --> 00:02.000 line:-2\nBottom\n\n"
      "00:00.000 --> 00:02.000\nAuto\n");
  ASSERT_EQ(webvtt.cues.size(), 3U);
  EXPECT_FALSE(webvtt.cues[0].line_auto);
  EXPECT_TRUE(webvtt.cues[2].line_auto);
  const auto boxes = CaptionBoxes(Captions(webvtt.cues, 1000000));
  ASSERT_EQ(boxes.size(), 3U);
  EXPECT_FLOAT_EQ(boxes[0].y, 0.0F);
  EXPECT_FLOAT_EQ(boxes[2].Bottom(), 270.0F);
  EXPECT_FLOAT_EQ(boxes[1].Bottom(), boxes[2].y);
}

TEST_F(ComposeTest, WrapsWideWebVttCuesWithoutMovingTheirAnchors) {
  const auto webvtt = umbra::player::WebVttParser::Parse(
      "WEBVTT\n\n"
      "00:00.000 --> 00:02.000 line:0 position:80%,line-left size:90%\n"
      "Wide words wrap before the edge\n\n"
      "00:00.100 --> 00:02.000 line:4 position:10%,center size:90%\n"
      "Wide words wrap before the edge\n\n"
      "00:00.200 --> 00:02.000 line:8 position:20%,line-right size:90%\n"
      "Wide words wrap before the edge\n");
  ASSERT_EQ(webvtt.cues.size(), 3U);
  const auto boxes = CaptionBoxes(Captions(webvtt.cues, 1000000));
  ASSERT_EQ(boxes.size(), 3U);

  constexpr float kTolerance = 1.0F;
  constexpr float kWidth = 480.0F;
  constexpr float kMaximumWidth = kWidth * 0.2F;
  const Style style = style_;
  const float step = style.font_caption + (2 * style.small);
  EXPECT_NEAR(boxes[0].Centre().x, kWidth * 0.9F, kTolerance);
  EXPECT_NEAR(boxes[1].Centre().x, kWidth * 0.1F, kTolerance);
  EXPECT_NEAR(boxes[2].Centre().x, kWidth * 0.1F, kTolerance);
  for (const Rect& box : boxes) {
    EXPECT_LE(box.width, kMaximumWidth + kTolerance);
    EXPECT_GT(box.height, step);
  }
}

TEST_F(ComposeTest, KeepsA608CaptionInTheLastColumnVisible) {
  auto cue = PercentLineCue("W", 0);
  cue.position = 96.875;
  cue.position_alignment = "line-left";
  cue.alignment = "start";
  const DrawList list = Captions({cue}, 500000);
  const auto boxes = CaptionBoxes(list);
  ASSERT_EQ(boxes.size(), 1U);

  constexpr float kViewportWidth = 480.0F;
  const Style style = style_;
  EXPECT_FLOAT_EQ(boxes[0].Right(), kViewportWidth);
  EXPECT_NEAR(boxes[0].width,
              (Advance("W") * style.font_caption) + (2 * style.small), 1.0F);
}

TEST_F(ComposeTest, MovesOverlappingWebVttBoxesInTheirSnapDirection) {
  const auto webvtt = umbra::player::WebVttParser::Parse(
      "WEBVTT\n\n"
      "00:00.000 --> 00:02.000 line:2 position:50%,center\nTop A\n\n"
      "00:00.100 --> 00:02.000 line:2 position:50%,center\nTop B\n\n"
      "00:00.200 --> 00:02.000 line:2 position:10%,line-left\nSide\n\n"
      "00:00.300 --> 00:02.000 line:-1 position:50%,center\nBottom A\n\n"
      "00:00.400 --> 00:02.000 line:-1 position:50%,center\nBottom B\n");
  ASSERT_EQ(webvtt.cues.size(), 5U);
  const auto boxes = CaptionBoxes(Captions(webvtt.cues, 1000000));
  ASSERT_EQ(boxes.size(), 5U);
  const Style style = style_;
  const float step = style.font_caption + (2 * style.small);
  constexpr float kTolerance = 1.0F;
  EXPECT_NEAR(boxes[0].y, 2 * step, kTolerance);
  EXPECT_NEAR(boxes[1].y, 3 * step, kTolerance);
  EXPECT_NEAR(boxes[2].y, 4 * step, kTolerance);
  EXPECT_NEAR(boxes[2].Centre().x, 264.0F, kTolerance);
  EXPECT_NEAR(boxes[3].y, 270.0F - step, kTolerance);
  EXPECT_NEAR(boxes[4].y, 270.0F - (2 * step), kTolerance);
}

TEST_F(ComposeTest, SnapsTheFirstLineOfMultilineWebVttCues) {
  const auto webvtt = umbra::player::WebVttParser::Parse(
      "WEBVTT\n\n"
      "00:00.000 --> 00:02.000 line:-3 position:10%,line-left "
      "size:40%\nA\nB\n\n"
      "00:00.100 --> 00:02.000 line:-1 position:90%,line-right "
      "size:40%\nC\nD\n");
  ASSERT_EQ(webvtt.cues.size(), 2U);
  const auto boxes = CaptionBoxes(Captions(webvtt.cues, 1000000));
  ASSERT_EQ(boxes.size(), 2U);
  const Style style = style_;
  const float step = style.font_caption + (2 * style.small);
  constexpr float kTolerance = 1.0F;
  EXPECT_NEAR(boxes[0].y, 270.0F - (3 * step), kTolerance);
  EXPECT_NEAR(boxes[1].y, 270.0F - (2 * step), kTolerance);
  EXPECT_LE(boxes[1].Bottom(), 270.0F);
}

struct SpecPlacementCase {
  std::optional<double> position;
  std::string position_alignment;
  double size;
  std::string text_align;
  std::optional<double> line_percent;
  std::string line_align;
  int snap_line;
};

float SpecMaximumSize(const std::string& position_alignment, float position) {
  if (position_alignment == "line-left") {
    return 100.0F - position;
  }
  if (position_alignment == "line-right") {
    return position;
  }
  return position <= 50.0F ? 2 * position : 2 * (100.0F - position);
}

std::string SpecComputedPositionAlignment(const SpecPlacementCase& item) {
  if (!item.position_alignment.empty()) {
    return item.position_alignment;
  }
  if (item.text_align == "left" || item.text_align == "start") {
    return "line-left";
  }
  if (item.text_align == "right" || item.text_align == "end") {
    return "line-right";
  }
  return "center";
}

float SpecComputedPosition(const SpecPlacementCase& item) {
  if (item.position.has_value()) {
    return static_cast<float>(*item.position);
  }
  if (item.text_align == "left") {
    return 0.0F;
  }
  if (item.text_align == "right") {
    return 100.0F;
  }
  return 50.0F;
}

float SpecTextLeft(const SpecPlacementCase& item, float viewport_width,
                   float text_width) {
  const float position = SpecComputedPosition(item);
  const std::string position_alignment = SpecComputedPositionAlignment(item);
  const float size = std::min(static_cast<float>(item.size),
                              SpecMaximumSize(position_alignment, position)) *
                     viewport_width / 100.0F;
  const float anchor = position * viewport_width / 100.0F;
  float box_left = anchor - (size / 2);
  if (position_alignment == "line-left") {
    box_left = anchor;
  } else if (position_alignment == "line-right") {
    box_left = anchor - size;
  }
  const float width = std::min(text_width, size);
  if (item.text_align == "center") {
    return box_left + ((size - width) / 2);
  }
  if (item.text_align == "right" || item.text_align == "end") {
    return box_left + size - width;
  }
  return box_left;
}

float SpecTextTop(const SpecPlacementCase& item, float viewport_height,
                  float step, float text_height) {
  if (item.line_percent.has_value()) {
    const float anchor =
        static_cast<float>(*item.line_percent) * viewport_height / 100.0F;
    if (item.line_align == "center") {
      return anchor - (text_height / 2);
    }
    if (item.line_align == "end") {
      return anchor - text_height;
    }
    return anchor;
  }
  if (item.snap_line >= 0) {
    return static_cast<float>(item.snap_line) * step;
  }
  return viewport_height - (static_cast<float>(-item.snap_line) * step);
}

std::string SpecSettingsOf(const SpecPlacementCase& item) {
  std::string settings;
  if (item.line_percent.has_value()) {
    settings += " line:" + std::to_string(*item.line_percent) + "%";
    if (!item.line_align.empty()) {
      settings += "," + item.line_align;
    }
  } else if (item.snap_line != -1) {
    settings += " line:" + std::to_string(item.snap_line);
  }
  if (item.position.has_value()) {
    settings += " position:" + std::to_string(*item.position) + "%";
    if (!item.position_alignment.empty()) {
      settings += "," + item.position_alignment;
    }
  }
  settings += " size:" + std::to_string(item.size) + "%";
  settings += " align:" + item.text_align;
  return settings;
}

TEST_F(ComposeTest, WebVttSingleCueBoxesFollowTheSpecificationMatrix) {
  const std::vector<std::optional<double>> positions = {
      std::nullopt, 0.0, 20.0, 50.0, 70.0, 100.0};
  const std::vector<std::string> position_alignments = {"", "line-left",
                                                        "center", "line-right"};
  const std::vector<double> sizes = {100.0, 60.0, 30.0};
  const std::vector<std::string> text_aligns = {"start", "left", "center",
                                                "end", "right"};
  const std::vector<float> widths = {480.0F, 640.0F};
  std::size_t checked = 0;
  for (const float viewport_width : widths) {
    for (const auto& position : positions) {
      for (const auto& position_alignment : position_alignments) {
        if (!position.has_value() && !position_alignment.empty()) {
          continue;
        }
        for (const double size : sizes) {
          for (const auto& text_align : text_aligns) {
            const SpecPlacementCase item{
                .position = position,
                .position_alignment = position_alignment,
                .size = size,
                .text_align = text_align,
                .line_percent = std::nullopt,
                .line_align = "",
                .snap_line = 2};
            const auto webvtt = umbra::player::WebVttParser::Parse(
                "WEBVTT\n\n00:00.000 --> 00:02.000 line:2" +
                SpecSettingsOf(item).substr(0) + "\nCaption text\n");
            ASSERT_EQ(webvtt.cues.size(), 1U) << SpecSettingsOf(item);
            const auto boxes = CaptionBoxes(
                RunCaptions(webvtt.cues, 1000000, Size{viewport_width, 270}));
            ASSERT_EQ(boxes.size(), 1U) << SpecSettingsOf(item);
            EXPECT_NEAR(boxes[0].x,
                        SpecTextLeft(item, viewport_width, boxes[0].width),
                        1.0F)
                << viewport_width << SpecSettingsOf(item);
            ++checked;
          }
        }
      }
    }
  }
  EXPECT_GT(checked, 400U);
}

TEST_F(ComposeTest, WebVttCueLinesFollowTheSpecificationMatrix) {
  const auto probe = umbra::player::WebVttParser::Parse(
      "WEBVTT\n\n00:00.000 --> 00:02.000\nProbe\n");
  ASSERT_EQ(probe.cues.size(), 1U);
  ASSERT_EQ(CaptionBoxes(Captions(probe.cues, 1000000)).size(), 1U);
  const Style style = style_;
  const float step = style.font_caption + (2 * style.small);
  const std::vector<int> snap_lines = {0, 1, 3, 5, -1, -2, -4, -5};
  const std::vector<double> percents = {0.0, 25.0, 50.0, 75.0, 90.0};
  const std::vector<std::string> line_aligns = {"", "center", "end"};
  std::size_t checked = 0;
  for (const int line : snap_lines) {
    const SpecPlacementCase item{.position = std::nullopt,
                                 .position_alignment = "",
                                 .size = 100.0,
                                 .text_align = "center",
                                 .line_percent = std::nullopt,
                                 .line_align = "",
                                 .snap_line = line};
    const auto webvtt = umbra::player::WebVttParser::Parse(
        "WEBVTT\n\n00:00.000 --> 00:02.000" + SpecSettingsOf(item) +
        "\nCaption text\n");
    ASSERT_EQ(webvtt.cues.size(), 1U);
    const auto boxes = CaptionBoxes(Captions(webvtt.cues, 1000000));
    ASSERT_EQ(boxes.size(), 1U);
    EXPECT_NEAR(boxes[0].y, SpecTextTop(item, 270.0F, step, boxes[0].height),
                1.0F)
        << line;
    ++checked;
  }
  for (const double percent : percents) {
    for (const auto& line_align : line_aligns) {
      const SpecPlacementCase item{.position = std::nullopt,
                                   .position_alignment = "",
                                   .size = 100.0,
                                   .text_align = "center",
                                   .line_percent = percent,
                                   .line_align = line_align,
                                   .snap_line = 0};
      const auto webvtt = umbra::player::WebVttParser::Parse(
          "WEBVTT\n\n00:00.000 --> 00:02.000" + SpecSettingsOf(item) +
          "\nCaption text\n");
      ASSERT_EQ(webvtt.cues.size(), 1U) << SpecSettingsOf(item);
      const auto boxes = CaptionBoxes(Captions(webvtt.cues, 1000000));
      ASSERT_EQ(boxes.size(), 1U);
      const float expected =
          std::clamp(SpecTextTop(item, 270.0F, step, boxes[0].height), 0.0F,
                     270.0F - boxes[0].height);
      EXPECT_NEAR(boxes[0].y, expected, 1.0F) << SpecSettingsOf(item);
      ++checked;
    }
  }
  EXPECT_GE(checked, 23U);
}

TEST_F(ComposeTest, WebVttOverlapFollowsTheCueBoxesAndNotTheTextWidth) {
  const std::vector<std::pair<std::string, std::string>> pairs = {
      {"line:2 position:25%,center size:50%",
       "line:2 position:75%,center size:50%"},
      {"line:2 position:25%,center size:50%",
       "line:2 position:74%,center size:51%"},
      {"line:2 position:50%,center size:80%",
       "line:2 position:50%,center size:80%"},
      {"line:2 position:0%,line-left size:40%",
       "line:2 position:40%,line-left size:60%"},
      {"line:2 position:0%,line-left size:41%",
       "line:2 position:40%,line-left size:60%"},
      {"line:-1 position:30%,center size:60%",
       "line:-1 position:70%,center size:60%"},
  };
  const std::vector<bool> stacked = {false, true, true, false, true, true};
  ASSERT_EQ(pairs.size(), stacked.size());
  const auto probe = umbra::player::WebVttParser::Parse(
      "WEBVTT\n\n00:00.000 --> 00:02.000\nProbe\n");
  ASSERT_EQ(CaptionBoxes(Captions(probe.cues, 1000000)).size(), 1U);
  const Style style = style_;
  const float step = style.font_caption + (2 * style.small);
  for (std::size_t index = 0; index < pairs.size(); ++index) {
    const auto webvtt = umbra::player::WebVttParser::Parse(
        "WEBVTT\n\n00:00.000 --> 00:02.000 " + pairs[index].first +
        "\nA\n\n00:00.100 --> 00:02.000 " + pairs[index].second + "\nB\n");
    ASSERT_EQ(webvtt.cues.size(), 2U) << index;
    const auto boxes = CaptionBoxes(Captions(webvtt.cues, 1000000));
    ASSERT_EQ(boxes.size(), 2U) << index;
    const float distance = std::abs(boxes[1].y - boxes[0].y);
    EXPECT_NEAR(distance, stacked[index] ? step : 0.0F, 1.0F) << index;
  }
}

TEST_F(ComposeTest, ShowsAnOverflowingWebVttCueOnceARowOpens) {
  const auto webvtt = umbra::player::WebVttParser::Parse(
      "WEBVTT\n\n"
      "00:00.000 --> 00:01.000 line:-1\nA\n\n"
      "00:00.100 --> 00:02.000 line:-1\nB\n\n"
      "00:00.200 --> 00:02.000 line:-1\nC\n");
  ASSERT_EQ(webvtt.cues.size(), 3U);
  const Style style = testing::ThemeStyle();
  const float step = style.font_caption + (2 * style.small);
  const Size viewport{480, 2 * step};
  const auto drawn_glyphs = [&](std::int64_t media_time_us) {
    const auto draw = RunCaptions(webvtt.cues, media_time_us, viewport);
    std::vector<std::uint32_t> glyphs;
    for (const DrawCommand& command : draw.Commands()) {
      if (const auto* glyph = std::get_if<GlyphCommand>(&command)) {
        glyphs.push_back(glyph->glyph);
      }
    }
    return glyphs;
  };
  const auto glyph_of = [](std::string_view text) {
    return Shaper().Shape(text, TextDirection::kLeftToRight).glyphs.at(0).glyph;
  };
  EXPECT_EQ(drawn_glyphs(500000), (std::vector{glyph_of("A"), glyph_of("B")}));
  EXPECT_EQ(drawn_glyphs(1500000), (std::vector{glyph_of("B"), glyph_of("C")}));
}

TEST_F(ComposeTest, FitsALowPositiveWebVttLineOnItsGrid) {
  const auto webvtt = umbra::player::WebVttParser::Parse(
      "WEBVTT\n\n00:00.000 --> 00:02.000 line:100\nA\nB\n");
  ASSERT_EQ(webvtt.cues.size(), 1U);
  const auto boxes = CaptionBoxes(Captions(webvtt.cues, 1000000));
  ASSERT_EQ(boxes.size(), 1U);
  const Style style = style_;
  const float step = style.font_caption + (2 * style.small);
  constexpr float kViewportHeight = 270.0F;
  constexpr float kTolerance = 1.0F;
  const float last_row = std::floor((kViewportHeight - boxes[0].height) / step);
  const float last_row_y = last_row * step;
  EXPECT_NEAR(boxes[0].y, last_row_y, kTolerance);
  EXPECT_LE(boxes[0].Bottom(), kViewportHeight);
}

TEST_F(ComposeTest, AlignsWebVttCuesByTheirAlignmentWhenPositionIsAutomatic) {
  const auto webvtt = umbra::player::WebVttParser::Parse(
      "WEBVTT\n\n00:00.000 --> 00:02.000 align:start line:0\nS\n\n"
      "00:00.000 --> 00:02.000 align:end line:2\nE\n\n"
      "00:00.000 --> 00:02.000 align:left line:4\nL\n\n"
      "00:00.000 --> 00:02.000 align:right line:6\nR\n");
  ASSERT_EQ(webvtt.cues.size(), 4U);
  const auto boxes = CaptionBoxes(Captions(webvtt.cues, 1000000));
  ASSERT_EQ(boxes.size(), 4U);
  EXPECT_FLOAT_EQ(boxes[0].x, 240.0F);
  EXPECT_FLOAT_EQ(boxes[1].Right(), 240.0F);
  EXPECT_FLOAT_EQ(boxes[2].x, 0.0F);
  EXPECT_FLOAT_EQ(boxes[3].Right(), 480.0F);
}

TEST_F(ComposeTest, AnchorsRightToLeftWebVttCuesFromTheResolvedEdge) {
  const auto webvtt = umbra::player::WebVttParser::Parse(
      "WEBVTT\n\n00:00.000 --> 00:02.000 align:start line:0\nשלום\n\n"
      "00:00.000 --> 00:02.000 align:end position:25% line:2\nשלום\n\n"
      "00:00.000 --> 00:02.000 align:start position:75% line:4\nשלום\n\n"
      "00:00.000 --> 00:02.000 align:start position:75%,line-left "
      "line:6\nשלום\n");
  ASSERT_EQ(webvtt.cues.size(), 4U);
  const auto boxes = CaptionBoxes(Captions(webvtt.cues, 1000000));
  ASSERT_EQ(boxes.size(), 4U);
  EXPECT_FLOAT_EQ(boxes[0].Right(), 240.0F);
  EXPECT_FLOAT_EQ(boxes[1].x, 120.0F);
  EXPECT_FLOAT_EQ(boxes[2].Right(), 360.0F);
  EXPECT_FLOAT_EQ(boxes[3].Right(), 480.0F);
}

TEST_F(ComposeTest, KeepsNonSnappedWebVttBoxesAtTheLogicalMidpoint) {
  const auto parsed = umbra::player::WebVttParser::Parse(
      "WEBVTT\n\n00:00.000 --> 00:02.000 align:start line:40%\n"
      "This wide caption contains enough words to wrap at half the "
      "viewport.\n");
  ASSERT_EQ(parsed.cues.size(), 1U);
  const auto boxes = CaptionBoxes(Captions(parsed.cues, 1000000));
  ASSERT_EQ(boxes.size(), 1U);
  EXPECT_FLOAT_EQ(boxes[0].x, 240.0F);
  EXPECT_FLOAT_EQ(boxes[0].y, 108.0F);
  EXPECT_LE(boxes[0].width, 240.0F);
  EXPECT_GT(boxes[0].height, style_.font_caption * 2);
}

TEST_F(ComposeTest, AnchorsExplicitWebVttMidpointsAtHalfTheViewport) {
  const auto webvtt = umbra::player::WebVttParser::Parse(
      "WEBVTT\n\n"
      "00:00.000 --> 00:02.000 position:50% align:left line:0\nL\n\n"
      "00:00.000 --> 00:02.000 align:right position:50% line:2\nR\n\n"
      "00:00.000 --> 00:02.000 align:start position:50% line:4\nS\n\n"
      "00:00.000 --> 00:02.000 position:50% align:end line:6\nE\n");
  ASSERT_EQ(webvtt.cues.size(), 4U);
  const auto boxes = CaptionBoxes(Captions(webvtt.cues, 1000000));
  ASSERT_EQ(boxes.size(), 4U);
  constexpr float kMidpoint = 240.0F;
  constexpr float kTolerance = 1.0F;
  EXPECT_NEAR(boxes[0].x, kMidpoint, kTolerance);
  EXPECT_NEAR(boxes[1].Right(), kMidpoint, kTolerance);
  EXPECT_NEAR(boxes[2].x, kMidpoint, kTolerance);
  EXPECT_NEAR(boxes[3].Right(), kMidpoint, kTolerance);
}

TEST_F(ComposeTest, AWordWiderThanTheCueSizeKeepsItsOwnLine) {
  auto cue = CaptionCue("Short Supercalifragilisticexpialidocious end");
  cue.size = 20;
  const DrawList list = RunCaptions({cue}, 500000, Size{480, 270});
  const auto boxes = CaptionBoxes(list);
  ASSERT_EQ(boxes.size(), 1U);
  EXPECT_LE(boxes[0].width, 96.0F);
  std::set<float> baselines;
  for (const DrawCommand& command : list.Commands()) {
    if (const auto* glyph = std::get_if<GlyphCommand>(&command)) {
      baselines.insert(glyph->origin.y);
    }
  }
  EXPECT_EQ(baselines.size(), 3U);
}

TEST_F(ComposeTest, WrappingKeepsEveryGlyphOfRightToLeftText) {
  const auto glyphs_of = [&](double size) {
    auto cue = CaptionCue("one two three four five six seven");
    cue.right_to_left = true;
    cue.size = size;
    const std::uint32_t space =
        Shaper().Shape(" ", TextDirection::kRightToLeft).glyphs.front().glyph;
    std::vector<std::uint32_t> glyphs;
    for (const DrawCommand& command :
         RunCaptions({cue}, 500000, Size{480, 270}).Commands()) {
      if (const auto* glyph = std::get_if<GlyphCommand>(&command)) {
        if (glyph->glyph != space) {
          glyphs.push_back(glyph->glyph);
        }
      }
    }
    std::ranges::sort(glyphs);
    return glyphs;
  };
  const auto whole = glyphs_of(100);
  EXPECT_FALSE(whole.empty());
  EXPECT_EQ(glyphs_of(20), whole);
}

TEST_F(ComposeTest, WrapsCjkTextThatHasNoSpaces) {
  std::string text;
  for (int index = 0; index < 40; ++index) {
    text += "\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E";
  }
  const auto cue = CaptionCue(text);
  const DrawList list = RunCaptions({cue}, 500000, Size{480, 270});
  std::set<float> baselines;
  float right_edge = 0;
  for (const DrawCommand& command : list.Commands()) {
    if (const auto* glyph = std::get_if<GlyphCommand>(&command)) {
      baselines.insert(glyph->origin.y);
      right_edge = std::max(right_edge, glyph->origin.x);
    }
  }
  EXPECT_GT(baselines.size(), 1U);
  EXPECT_LE(right_edge, 480.0F);
}

TEST_F(ComposeTest, WrapsLongHyphenatedWordAfterTheHyphen) {
  const std::string word = "well-known-and-extremely-long-hyphenated-compound";
  auto cue = CaptionCue(word + word);
  cue.size = 40;
  const DrawList list = RunCaptions({cue}, 500000, Size{480, 270});
  std::set<float> baselines;
  for (const DrawCommand& command : list.Commands()) {
    if (const auto* glyph = std::get_if<GlyphCommand>(&command)) {
      baselines.insert(glyph->origin.y);
    }
  }
  EXPECT_GT(baselines.size(), 1U);
}

TEST_F(ComposeTest, KeepsLineBreaksAsSeparateCaptionLines) {
  const auto webvtt = umbra::player::WebVttParser::Parse(
      "WEBVTT\n\n00:00.000 --> 00:02.000\nFirst\nSecond line\n");
  ASSERT_EQ(webvtt.cues.size(), 1U);
  const DrawList list = Captions(webvtt.cues, 1000000);
  const auto boxes = CaptionBoxes(list);
  ASSERT_EQ(boxes.size(), 1U);
  const Style style = style_;
  EXPECT_GT(boxes[0].height, 2 * style.font_caption);
  std::set<float> baselines;
  for (const DrawCommand& command : list.Commands()) {
    if (const auto* glyph = std::get_if<GlyphCommand>(&command)) {
      baselines.insert(glyph->origin.y);
    }
  }
  EXPECT_EQ(baselines.size(), 2U);
}

TEST_F(ComposeTest, MirrorsStartAndEndAlignmentForRightToLeftCues) {
  auto cue = CaptionCue("A");
  cue.right_to_left = true;
  cue.alignment = "start";
  cue.position_alignment = "auto";
  const auto boxes = CaptionBoxes(RunCaptions({cue}, 500000, Size{480, 270}));
  ASSERT_EQ(boxes.size(), 1U);
  EXPECT_FLOAT_EQ(boxes[0].Right(), 480.0F);
}

TEST_F(ComposeTest, AvoidsOverlapsForAlignmentOnlyAssCues) {
  for (const std::string alignment : {"2", "8"}) {
    std::string script =
        "[Events]\nFormat: Start,End,Text\n"
        "Dialogue: 0:00:00.00,0:00:02.00,{\\an";
    script += alignment;
    script += "}A\nDialogue: 0:00:00.00,0:00:02.00,{\\an";
    script += alignment;
    script += "}B\n";
    const auto parsed = umbra::player::AssParser::Parse(script);
    ASSERT_EQ(parsed.cues.size(), 2U);
    const DrawList list = Captions(parsed.cues, 1000000);
    ASSERT_EQ(list.Size(), 4U);
    const auto* first = std::get_if<RoundedRectCommand>(list.Commands().data());
    const auto* second = std::get_if<RoundedRectCommand>(&list.Commands()[1]);
    ASSERT_NE(first, nullptr);
    ASSERT_NE(second, nullptr);
    if (alignment == "2") {
      EXPECT_LE(second->rect.Bottom(), first->rect.y);
    } else {
      EXPECT_GE(second->rect.y, first->rect.Bottom());
    }
  }
}

TEST_F(ComposeTest, InsetsAssCuesByTheirMargins) {
  const auto bare = umbra::player::AssParser::Parse(
      "[Script Info]\nPlayResX: 480\nPlayResY: 270\n"
      "[V4+ Styles]\nFormat: Name, Fontsize, Alignment, MarginL, MarginR, "
      "MarginV\nStyle: Default,20,7,0,0,0\nStyle: Inset,20,7,60,0,30\n"
      "[Events]\nFormat: Start,End,Style,Text\n"
      "Dialogue: 0:00:00.00,0:00:02.00,Default,Text\n"
      "Dialogue: 0:00:00.00,0:00:02.00,Inset,Text\n");
  ASSERT_EQ(bare.cues.size(), 2U);
  const auto plain = CaptionBoxes(Captions({bare.cues[0]}, 1000000));
  const auto inset = CaptionBoxes(Captions({bare.cues[1]}, 1000000));
  ASSERT_EQ(plain.size(), 1U);
  ASSERT_EQ(inset.size(), 1U);
  EXPECT_NEAR(inset[0].x - plain[0].x, 60.0F, 0.01F);
  EXPECT_NEAR(inset[0].y - plain[0].y, 30.0F, 0.01F);
}

TEST_F(ComposeTest, IsADeterministicFunctionOfItsInputs) {
  const DrawList first = Run(testing::Playing, 1.0F, 1234);
  const DrawList second = Run(testing::Playing, 1.0F, 1234);
  EXPECT_EQ(first, second);
  EXPECT_EQ(first.Describe(), second.Describe());
  EXPECT_FALSE(first.Empty());
}

TEST_F(ComposeTest, HiddenChromeDrawsNothing) {
  const DrawList list = Run(testing::Playing, 0.0F);
  EXPECT_TRUE(list.Empty());
}

TEST_F(ComposeTest, ChromeAlphaScalesEveryChromeColour) {
  const DrawList list = Run(testing::Playing, 0.5F);
  for (const DrawCommand& command : list.Commands()) {
    if (const auto* box = std::get_if<RoundedRectCommand>(&command)) {
      EXPECT_LE(box->fill.alpha, 0.5F + 1e-6F);
    }
  }
}

TEST_F(ComposeTest, PositionOffsetTranslatesCaptionGroupAndPreservesSpacing) {
  const std::vector cues = {PercentLineCue("A", 50), PercentLineCue("B", 50)};
  const Size viewport{480, 270};
  const auto baseline = CaptionBoxes(RunCaptions(cues, 500000, viewport));
  ASSERT_EQ(baseline.size(), 2U);

  penumbra::CaptionPreferences preferences;
  preferences.position_offset_percent = 10;
  const auto down =
      CaptionBoxes(RunCaptions(cues, 500000, viewport, preferences));
  ASSERT_EQ(down.size(), 2U);
  EXPECT_FLOAT_EQ(down[0].y - baseline[0].y, 27.0F);
  EXPECT_FLOAT_EQ(down[1].y - baseline[1].y, 27.0F);
  EXPECT_FLOAT_EQ(down[1].y - down[0].y, baseline[1].y - baseline[0].y);

  preferences.position_offset_percent = -10;
  const auto up =
      CaptionBoxes(RunCaptions(cues, 500000, viewport, preferences));
  ASSERT_EQ(up.size(), 2U);
  EXPECT_FLOAT_EQ(up[0].y - baseline[0].y, -27.0F);
  EXPECT_FLOAT_EQ(up[1].y - baseline[1].y, -27.0F);

  preferences.position_offset_percent = 0;
  const auto zero =
      CaptionBoxes(RunCaptions(cues, 500000, viewport, preferences));
  ASSERT_EQ(zero.size(), 2U);
  EXPECT_FLOAT_EQ(zero[0].y, baseline[0].y);
  EXPECT_FLOAT_EQ(zero[1].y, baseline[1].y);
}

TEST_F(ComposeTest, PositionOffsetClampsCaptionGroupToViewport) {
  const auto cue = PercentLineCue("A", 50);
  const Size viewport{480, 270};
  penumbra::CaptionPreferences preferences;
  preferences.position_offset_percent = 50;
  const auto down =
      CaptionBoxes(RunCaptions({cue}, 500000, viewport, preferences));
  ASSERT_EQ(down.size(), 1U);
  EXPECT_FLOAT_EQ(down[0].Bottom(), viewport.height);

  preferences.position_offset_percent = -50;
  const auto up =
      CaptionBoxes(RunCaptions({cue}, 500000, viewport, preferences));
  ASSERT_EQ(up.size(), 1U);
  EXPECT_FLOAT_EQ(up[0].y, 0.0F);
}

TEST_F(ComposeTest, PositionOffsetKeepsATallCaptionInsideTheViewport) {
  const auto cue = PercentLineCue("A", 90);
  const Size viewport{480, 20};
  const auto baseline = CaptionBoxes(RunCaptions({cue}, 500000, viewport));
  ASSERT_EQ(baseline.size(), 1U);
  EXPECT_FLOAT_EQ(baseline[0].y, 0.0F);
  EXPECT_FLOAT_EQ(baseline[0].height, viewport.height);

  penumbra::CaptionPreferences preferences;
  preferences.position_offset_percent = 10;
  const auto shifted =
      CaptionBoxes(RunCaptions({cue}, 500000, viewport, preferences));
  ASSERT_EQ(shifted.size(), 1U);
  EXPECT_EQ(shifted[0], baseline[0]);
}

TEST_F(ComposeTest, InvalidPositionOffsetsAreIgnoredAndLogged) {
  class CapturingSink final : public umbra::observability::Sink {
   public:
    void Write(const umbra::observability::LogRecord& record) override {
      messages.push_back(record.message);
    }
    std::vector<std::string> messages;
  };
  const auto cue = CaptionCue("A");
  const Size viewport{480, 270};
  const auto baseline = CaptionBoxes(RunCaptions({cue}, 500000, viewport));
  ASSERT_EQ(baseline.size(), 1U);
  const auto sink = std::make_shared<CapturingSink>();
  umbra::observability::SetSink(sink);
  penumbra::CaptionPreferences preferences;
  for (const int offset : {-51, 51, std::numeric_limits<int>::max()}) {
    preferences.position_offset_percent = offset;
    const auto boxes =
        CaptionBoxes(RunCaptions({cue}, 500000, viewport, preferences));
    EXPECT_EQ(boxes.size(), 1U);
    if (boxes.size() == 1U) {
      EXPECT_FLOAT_EQ(boxes[0].y, baseline[0].y);
    }
  }
  umbra::observability::SetSink(nullptr);
  EXPECT_TRUE(std::ranges::any_of(sink->messages, [](const auto& message) {
    return message == "Invalid caption position offset preference";
  }));
}

class CaptionControlsTest : public ComposeTest {
 protected:
  static constexpr Size kViewport{480, 270};

  static umbra::player::TextCue BottomCue(std::string text) {
    return CaptionCue(std::move(text));
  }

  Rect OnlyBox(const std::vector<umbra::player::TextCue>& cues, float alpha,
               const CaptionLayoutOptions& options = {},
               penumbra::CaptionPreferences preferences = {}) {
    const auto boxes = CaptionBoxes(RunCaptions(
        cues, 500000, kViewport, preferences, Rect{}, alpha, options));
    EXPECT_FALSE(boxes.empty());
    return boxes.empty() ? Rect{} : boxes.front();
  }
};

TEST_F(CaptionControlsTest, VisibleControlsMoveBottomCaptionsAboveTheBand) {
  const std::vector cues = {BottomCue("A")};
  const Rect hidden = OnlyBox(cues, 0);
  ASSERT_GT(hidden.Bottom(), layout_.band.y);
  const Rect shown = OnlyBox(cues, 1);
  EXPECT_LE(shown.Bottom(), layout_.band.y + 0.001F);
  EXPECT_FLOAT_EQ(shown.height, hidden.height);
  EXPECT_FLOAT_EQ(shown.x, hidden.x);
  EXPECT_LT(shown.y, hidden.y);
}

TEST_F(CaptionControlsTest, HidingTheControlsRestoresTheOriginalPosition) {
  const std::vector cues = {BottomCue("A")};
  const Rect hidden = OnlyBox(cues, 0);
  const Rect shown = OnlyBox(cues, 1);
  const Rect hiding = OnlyBox(cues, 0.5F);
  EXPECT_GT(hiding.y, shown.y);
  EXPECT_LT(hiding.y, hidden.y);
  EXPECT_EQ(OnlyBox(cues, 0), hidden);
  EXPECT_EQ(OnlyBox(cues, 1), shown);
}

TEST_F(CaptionControlsTest, MovingForTheControlsOnlyTranslatesTheGlyphs) {
  const std::vector cues = {BottomCue("AB")};
  const auto glyphs = [&](float alpha) {
    std::vector<GlyphCommand> result;
    for (const DrawCommand& command :
         RunCaptions(cues, 500000, kViewport, {}, Rect{}, alpha, {})
             .Commands()) {
      if (const auto* glyph = std::get_if<GlyphCommand>(&command)) {
        result.push_back(*glyph);
      }
      if (result.size() == 2U) {
        break;
      }
    }
    return result;
  };
  const auto hidden = glyphs(0);
  const auto shown = glyphs(1);
  ASSERT_EQ(hidden.size(), 2U);
  ASSERT_EQ(shown.size(), 2U);
  const float delta = shown[0].origin.y - hidden[0].origin.y;
  EXPECT_LT(delta, 0.0F);
  for (std::size_t index = 0; index < hidden.size(); ++index) {
    EXPECT_EQ(shown[index].glyph, hidden[index].glyph);
    EXPECT_FLOAT_EQ(shown[index].font_size, hidden[index].font_size);
    EXPECT_FLOAT_EQ(shown[index].origin.x, hidden[index].origin.x);
    EXPECT_FLOAT_EQ(shown[index].origin.y - hidden[index].origin.y, delta);
  }
}

TEST_F(CaptionControlsTest, AvoidanceCanBeDisabled) {
  const std::vector cues = {BottomCue("A")};
  const Rect hidden = OnlyBox(cues, 0);
  CaptionLayoutOptions options;
  options.avoid_controls = false;
  EXPECT_EQ(OnlyBox(cues, 1, options), hidden);
  EXPECT_EQ(OnlyBox(cues, 0.5F, options), hidden);
}

TEST_F(CaptionControlsTest, CaptionsAboveTheBandDoNotMove) {
  const std::vector cues = {PercentLineCue("A", 10)};
  const Rect hidden = OnlyBox(cues, 0);
  ASSERT_LT(hidden.Bottom(), layout_.band.y);
  EXPECT_EQ(OnlyBox(cues, 1), hidden);
}

TEST_F(CaptionControlsTest, PositionOffsetCannotPushCaptionsIntoTheControls) {
  penumbra::CaptionPreferences preferences;
  preferences.position_offset_percent = 50;
  const std::vector cues = {BottomCue("A")};
  const Rect shown = OnlyBox(cues, 1, {}, preferences);
  EXPECT_LE(shown.Bottom(), layout_.band.y + 0.001F);
  CaptionLayoutOptions options;
  options.avoid_controls = false;
  EXPECT_GT(OnlyBox(cues, 1, options, preferences).Bottom(), layout_.band.y);
}

TEST_F(CaptionControlsTest, PositionedCaptionsAvoidTheBandInsideTheVideoRect) {
  const auto parsed = umbra::player::AssParser::Parse(
      "[Script Info]\nPlayResX: 480\nPlayResY: 270\n"
      "[Events]\nFormat: Start,End,Text\n"
      "Dialogue: 0:00:00.00,0:00:10.00,{\\an2\\pos(240,268)}Low\n");
  ASSERT_EQ(parsed.cues.size(), 1U);
  const Rect video{0, 0, 480, 270};
  const auto place = [&](float alpha) {
    const auto boxes = CaptionBoxes(
        RunCaptions(parsed.cues, 500000, kViewport, {}, video, alpha, {}));
    EXPECT_FALSE(boxes.empty());
    return boxes.empty() ? Rect{} : boxes.front();
  };
  const Rect hidden = place(0);
  ASSERT_GT(hidden.Bottom(), layout_.band.y);
  EXPECT_LE(place(1).Bottom(), layout_.band.y + 0.001F);
  EXPECT_EQ(place(0), hidden);
}

TEST_F(CaptionControlsTest, SafeAreaKeepsCaptionsInsideTheCentredFraction) {
  const std::vector cues = {BottomCue("A")};
  CaptionLayoutOptions options;
  options.safe_area_percent = 80;
  const Rect box = OnlyBox(cues, 0, options);
  EXPECT_LE(box.Bottom(), (kViewport.height * 0.9F) + 0.001F);
  EXPECT_GE(box.x, (kViewport.width * 0.1F) - 0.001F);
  EXPECT_LE(box.Right(), (kViewport.width * 0.9F) + 0.001F);
  EXPECT_GT(OnlyBox(cues, 0).Bottom(), box.Bottom());
}

TEST_F(CaptionControlsTest, SafeAreaPercentIsClampedToItsRange) {
  const std::vector cues = {BottomCue("A")};
  CaptionLayoutOptions options;
  options.safe_area_percent = 10;
  const Rect tight = OnlyBox(cues, 0, options);
  options.safe_area_percent = 80;
  EXPECT_EQ(OnlyBox(cues, 0, options), tight);
  options.safe_area_percent = 500;
  EXPECT_EQ(OnlyBox(cues, 0, options), OnlyBox(cues, 0));
}

TEST_F(ComposeTest, AvoidsActiveCaptionOverlapsAndKeepsCueIdentity) {
  auto inactive = CaptionCue("X");
  inactive.start_time = 2;
  inactive.end_time = 3;
  const std::vector cues = {inactive, CaptionCue("A"), CaptionCue("B")};

  const DrawList list = RunCaptions(cues, 500000, Size{480, 270});
  const DrawList repeated = RunCaptions(cues, 500000, Size{480, 270});
  EXPECT_EQ(list, repeated);

  const std::vector<Rect> boxes = CaptionBoxes(list);
  ASSERT_EQ(boxes.size(), 2U);
  const Style style = style_;
  EXPECT_FLOAT_EQ(boxes[0].x, (480.0F - boxes[0].width) / 2.0F);
  EXPECT_FLOAT_EQ(boxes[0].Bottom(), 270.0F);
  EXPECT_FLOAT_EQ(boxes[1].Bottom(), boxes[0].y);
  EXPECT_FLOAT_EQ(boxes[0].height, style.font_caption + (2 * style.small));

  std::vector<std::uint32_t> glyphs;
  for (const DrawCommand& command : list.Commands()) {
    if (const auto* glyph = std::get_if<GlyphCommand>(&command)) {
      glyphs.push_back(glyph->glyph);
    }
  }
  ASSERT_EQ(glyphs.size(), 2U);
  EXPECT_EQ(
      glyphs[0],
      Shaper().Shape("A", TextDirection::kLeftToRight).glyphs.front().glyph);
  EXPECT_EQ(
      glyphs[1],
      Shaper().Shape("B", TextDirection::kLeftToRight).glyphs.front().glyph);
}

TEST_F(ComposeTest, CaptionsWithoutALineSitOnTheLastLineAndAreCentred) {
  const DrawList list = RunCaptions({CaptionCue("A")}, 500000, Size{480, 270});
  const std::vector<Rect> boxes = CaptionBoxes(list);
  ASSERT_EQ(boxes.size(), 1U);
  EXPECT_LT(boxes[0].width, 480.0F);
  EXPECT_FLOAT_EQ(boxes[0].Centre().x, 240.0F);
  EXPECT_FLOAT_EQ(boxes[0].Bottom(), 270.0F);
}

TEST_F(ComposeTest, PercentageCaptionsTallerThanTheViewportAreClampedToIt) {
  Compute(testing::Playing, Size{480, 270});
  const Style style = style_;
  for (const float scale : {1.0F, 2.0F}) {
    penumbra::CaptionPreferences preferences;
    preferences.font_size_scale = scale;
    const Size viewport{480, style.font_caption * scale / 2};
    const auto boxes = CaptionBoxes(
        RunCaptions({PercentLineCue("A", 90)}, 500000, viewport, preferences));
    ASSERT_EQ(boxes.size(), 1U);
    EXPECT_FLOAT_EQ(boxes[0].y, 0.0F);
    EXPECT_FLOAT_EQ(boxes[0].height, viewport.height);
  }
}

TEST_F(ComposeTest, ShowsATallSnappedWebVttCueAfterTheViewportGrows) {
  const auto webvtt = umbra::player::WebVttParser::Parse(
      "WEBVTT\n\n00:00.000 --> 00:02.000 line:-1\nA\nB\n");
  ASSERT_EQ(webvtt.cues.size(), 1U);
  const Style style = testing::ThemeStyle();
  const float step = style.font_caption + (2 * style.small);
  constexpr float kWidth = 480.0F;
  EXPECT_TRUE(RunCaptions(webvtt.cues, 500000, Size{kWidth, step}).Empty());
  const auto boxes =
      CaptionBoxes(RunCaptions(webvtt.cues, 500000, Size{kWidth, 3 * step}));
  ASSERT_EQ(boxes.size(), 1U);
  EXPECT_NEAR(boxes[0].y, step, 1.0F);
  EXPECT_FLOAT_EQ(boxes[0].height,
                  (2 * style.font_caption) + (2 * style.small));
}

TEST_F(ComposeTest, ResolvedPreferencesRestyleAndHideCaptions) {
  umbra::settings::Store store(umbra::settings::GetRegistry(),
                               umbra::settings::Platform::kMacos);
  auto cue = CaptionCue("A");
  cue.runs.front().font_size = 20;
  cue.runs.front().has_foreground_color = true;
  cue.runs.front().foreground_argb = 0x80402010;
  const std::vector cues = {cue, cue};
  const Size viewport{480, 270};
  const auto baseline = RunCaptions(cues, 500000, viewport);
  const auto& base_box = std::get<RoundedRectCommand>(baseline.Commands()[0]);
  const auto& base_glyph = std::get<GlyphCommand>(baseline.Commands()[2]);
  EXPECT_FLOAT_EQ(base_glyph.font_size, 20);
  EXPECT_FLOAT_EQ(base_glyph.color.red, 64.0F / 255.0F);
  EXPECT_NEAR(base_glyph.color.alpha, 128.0F / 255.0F, 2e-5F);

  penumbra::CaptionPreferences platform;
  platform.font_size_scale = 1.5;
  platform.text_color =
      penumbra::CaptionColor{.red = 255, .green = 0, .blue = 0};
  platform.background_opacity = 0.25;
  ASSERT_TRUE(store
                  .Set(umbra::settings::Layer::kUser,
                       umbra::settings::kTextTextOpacityPercent,
                       std::int64_t{0})
                  .ok());
  ASSERT_TRUE(store
                  .Set(umbra::settings::Layer::kUser,
                       umbra::settings::kTextTextColour, std::string("#00FF80"))
                  .ok());
  const auto resolved =
      umbra::text::ResolveCaptionPreferences(store.TakeSnapshot(), platform);
  const auto changed = RunCaptions(cues, 500000, viewport, resolved);
  const auto& box = std::get<RoundedRectCommand>(changed.Commands()[0]);
  const auto& glyph = std::get<GlyphCommand>(changed.Commands()[2]);
  EXPECT_FLOAT_EQ(box.rect.height, base_box.rect.height * 1.5F);
  EXPECT_EQ(box.fill.red, base_box.fill.red);
  EXPECT_EQ(box.fill.green, base_box.fill.green);
  EXPECT_EQ(box.fill.blue, base_box.fill.blue);
  EXPECT_FLOAT_EQ(box.fill.alpha, 0.25F);
  EXPECT_FLOAT_EQ(glyph.font_size, 30);
  EXPECT_EQ(glyph.color, (Rgba{0, 1, 128.0F / 255.0F, 0}));
  const auto boxes = CaptionBoxes(changed);
  ASSERT_EQ(boxes.size(), 2U);
  EXPECT_LE(boxes[1].Bottom(), boxes[0].y);

  ASSERT_TRUE(store
                  .Set(umbra::settings::Layer::kUser,
                       umbra::settings::kTextEnabled, false)
                  .ok());
  EXPECT_TRUE(RunCaptions(cues, 500000, viewport,
                          umbra::text::ResolveCaptionPreferences(
                              store.TakeSnapshot(), platform))
                  .Empty());
  ASSERT_TRUE(store
                  .Set(umbra::settings::Layer::kUser,
                       umbra::settings::kTextEnabled, true)
                  .ok());
  ASSERT_TRUE(store
                  .Set(umbra::settings::Layer::kUser,
                       umbra::settings::kTextStyleSource,
                       umbra::settings::TextStyleSource::kSettings)
                  .ok());
  const auto settings_only = RunCaptions(
      cues, 500000, viewport,
      umbra::text::ResolveCaptionPreferences(store.TakeSnapshot(), platform));
  EXPECT_FLOAT_EQ(std::get<GlyphCommand>(settings_only.Commands()[2]).font_size,
                  20);
  EXPECT_EQ(std::get<RoundedRectCommand>(settings_only.Commands()[0]).fill,
            base_box.fill);
}

TEST_F(ComposeTest, CaptionColourAndOpacityOverrideIndependently) {
  auto cue = CaptionCue("A");
  cue.runs.front().has_foreground_color = true;
  cue.runs.front().foreground_argb = 0x80402010;
  const auto original = RunCaptions({cue}, 500000, Size{480, 270});
  penumbra::CaptionPreferences preferences;
  preferences.text_opacity = 1;
  preferences.background_color =
      penumbra::CaptionColor{.red = 3, .green = 6, .blue = 9};
  const auto changed = RunCaptions({cue}, 500000, Size{480, 270}, preferences);
  const auto original_glyph = std::get<GlyphCommand>(original.Commands()[1]);
  const auto glyph = std::get<GlyphCommand>(changed.Commands()[1]);
  EXPECT_FLOAT_EQ(glyph.color.red, original_glyph.color.red);
  EXPECT_FLOAT_EQ(glyph.color.green, original_glyph.color.green);
  EXPECT_FLOAT_EQ(glyph.color.blue, original_glyph.color.blue);
  EXPECT_FLOAT_EQ(glyph.color.alpha, 1);
  const auto box = std::get<RoundedRectCommand>(changed.Commands()[0]);
  EXPECT_FLOAT_EQ(box.fill.red, 3.0F / 255.0F);
  EXPECT_FLOAT_EQ(box.fill.green, 6.0F / 255.0F);
  EXPECT_FLOAT_EQ(box.fill.blue, 9.0F / 255.0F);
  EXPECT_FLOAT_EQ(
      box.fill.alpha,
      std::get<RoundedRectCommand>(original.Commands()[0]).fill.alpha);

  preferences = {};
  preferences.text_color =
      penumbra::CaptionColor{.red = 1, .green = 2, .blue = 3};
  preferences.background_opacity = 0;
  const auto swapped = RunCaptions({cue}, 500000, Size{480, 270}, preferences);
  const auto swapped_glyph = std::get<GlyphCommand>(swapped.Commands()[1]);
  EXPECT_FLOAT_EQ(swapped_glyph.color.red, 1.0F / 255.0F);
  EXPECT_FLOAT_EQ(swapped_glyph.color.alpha, original_glyph.color.alpha);
  EXPECT_FLOAT_EQ(
      std::get<RoundedRectCommand>(swapped.Commands()[0]).fill.alpha, 0);
}

std::vector<GlyphCommand> GlyphsOf(const DrawList& list) {
  std::vector<GlyphCommand> glyphs;
  for (const DrawCommand& command : list.Commands()) {
    if (const auto* glyph = std::get_if<GlyphCommand>(&command)) {
      glyphs.push_back(*glyph);
    }
  }
  return glyphs;
}

TEST_F(ComposeTest, PreservesLatinGlyphOrderInRightToLeftWebVttCues) {
  const ShapedText latin = Shaper().Shape("abc", TextDirection::kLeftToRight);
  ASSERT_EQ(latin.glyphs.size(), 3U);
  for (const std::string_view text : {"&rlm;<b>abc</b>", "&rlm;abc"}) {
    SCOPED_TRACE(text);
    std::string document = "WEBVTT\n\n00:00.000 --> 00:02.000 align:start\n";
    document.append(text);
    document += '\n';
    const auto parsed = umbra::player::WebVttParser::Parse(document);
    ASSERT_EQ(parsed.cues.size(), 1U);
    const DrawList list = Captions(parsed.cues, 1000000);
    const auto boxes = CaptionBoxes(list);
    ASSERT_EQ(boxes.size(), 1U);
    EXPECT_FLOAT_EQ(boxes[0].Right(), 240.0F);
    const auto glyphs = GlyphsOf(list);
    ASSERT_GE(glyphs.size(), latin.glyphs.size());
    for (std::size_t i = 0; i < latin.glyphs.size(); ++i) {
      EXPECT_EQ(glyphs[i].glyph, latin.glyphs[i].glyph);
    }
  }
}

TEST_F(ComposeTest, PreservesLatinGlyphOrderAfterHebrewInOneWebVttRun) {
  const auto parsed = umbra::player::WebVttParser::Parse(
      "WEBVTT\n\n00:00.000 --> 00:02.000 align:start\nשלום abc\n");
  ASSERT_EQ(parsed.cues.size(), 1U);
  ASSERT_EQ(parsed.cues[0].runs.size(), 1U);
  const auto glyphs = GlyphsOf(Captions(parsed.cues, 1000000));
  const auto latin = Shaper().Shape("abc", TextDirection::kLeftToRight);
  ASSERT_EQ(latin.glyphs.size(), 3U);
  const auto match = std::ranges::search(
      glyphs, latin.glyphs, {}, &GlyphCommand::glyph, &ShapedGlyph::glyph);
  ASSERT_FALSE(match.empty());
  EXPECT_EQ(match.begin(), glyphs.begin());
}

TEST_F(ComposeTest, WrapsMixedWebVttTextBeforeReorderingItsStyledSpans) {
  const auto parsed = umbra::player::WebVttParser::Parse(
      "WEBVTT\n\n00:00.000 --> 00:02.000 align:start size:20%\n"
      "שלוםשלוםשלוםשלוםשלוםשלום abc <b>de</b>f\n");
  ASSERT_EQ(parsed.cues.size(), 1U);
  const auto glyphs = GlyphsOf(Captions(parsed.cues, 1000000));
  const auto latin = Shaper().Shape("abc def", TextDirection::kLeftToRight);
  ASSERT_GT(glyphs.size(), latin.glyphs.size());
  const auto second_line = std::span(glyphs).last(latin.glyphs.size());
  EXPECT_GT(second_line.front().origin.y, glyphs.front().origin.y);
  for (std::size_t i = 0; i < latin.glyphs.size(); ++i) {
    EXPECT_EQ(second_line[i].glyph, latin.glyphs[i].glyph);
    EXPECT_EQ(second_line[i].origin.y, second_line.front().origin.y);
  }
}

TEST_F(ComposeTest, PreservesCjkGlyphOrderAndStylesAcrossLineWraps) {
  const auto parsed = umbra::player::WebVttParser::Parse(
      "WEBVTT\n\n00:00.000 --> 00:02.000 size:12%\n"
      "<b>日本</b><i>語テ</i>スト日本語テスト\n");
  ASSERT_EQ(parsed.cues.size(), 1U);
  const auto glyphs = GlyphsOf(Captions(parsed.cues, 1000000));
  ASSERT_EQ(glyphs.size(), 12U);
  std::set<float> baselines;
  for (std::size_t i = 0; i < glyphs.size(); ++i) {
    baselines.insert(glyphs[i].origin.y);
    if (i > 0 && glyphs[i].origin.y == glyphs[i - 1].origin.y) {
      EXPECT_GT(glyphs[i].origin.x, glyphs[i - 1].origin.x);
    }
    if (i < 2) {
      EXPECT_EQ(glyphs[i].style, (GlyphStyle{.bold = true, .italic = false}));
    } else if (i < 4) {
      EXPECT_EQ(glyphs[i].style, (GlyphStyle{.bold = false, .italic = true}));
    } else {
      EXPECT_EQ(glyphs[i].style, (GlyphStyle{.bold = false, .italic = false}));
    }
  }
  EXPECT_GT(baselines.size(), 1U);
}

TEST_F(ComposeTest, OrdersMixedBidiAndCjkRunsVisually) {
  const auto latin = Shaper().Shape("English", TextDirection::kLeftToRight);
  ASSERT_EQ(latin.glyphs.size(), 7U);
  const auto check_order = [&](std::string_view text, bool rtl_base) {
    SCOPED_TRACE(text);
    std::string document = "WEBVTT\n\n00:00.000 --> 00:02.000\n";
    document.append(text);
    document += '\n';
    const auto parsed = umbra::player::WebVttParser::Parse(document);
    ASSERT_EQ(parsed.cues.size(), 1U);
    const auto glyphs = GlyphsOf(Captions(parsed.cues, 1000000));
    const auto match = std::ranges::search(
        glyphs, latin.glyphs, {}, &GlyphCommand::glyph, &ShapedGlyph::glyph);
    ASSERT_FALSE(match.empty());
    ASSERT_GE(glyphs.size(), latin.glyphs.size() + 3U);
    const auto cjk =
        rtl_base ? std::span(glyphs).first(3) : std::span(glyphs).last(3);
    for (std::size_t i = 1; i < cjk.size(); ++i) {
      EXPECT_GT(cjk[i].origin.x, cjk[i - 1].origin.x);
    }
    if (rtl_base) {
      EXPECT_GT(match.begin() - glyphs.begin(), 3);
      EXPECT_GT(match.front().origin.x, cjk.back().origin.x);
    } else {
      EXPECT_EQ(match.begin(), glyphs.begin());
      EXPECT_LT(match.back().origin.x, cjk.front().origin.x);
    }
  };
  check_order("English שלום 日本語", false);
  check_order("&rlm;English שלום 日本語", true);
}

TEST_F(ComposeTest, EdgeStylesDrawOffsetCopiesBeforeTheGlyphs) {
  struct Case {
    penumbra::CaptionEdgeStyle edge;
    std::size_t layers;
  };
  const auto cue = CaptionCue("A");
  const auto plain = GlyphsOf(RunCaptions({cue}, 500000, Size{480, 270}));
  ASSERT_EQ(plain.size(), 1U);
  for (const Case& test_case :
       {Case{.edge = penumbra::CaptionEdgeStyle::kNone, .layers = 0},
        Case{.edge = penumbra::CaptionEdgeStyle::kUniform, .layers = 8},
        Case{.edge = penumbra::CaptionEdgeStyle::kDropShadow, .layers = 1},
        Case{.edge = penumbra::CaptionEdgeStyle::kRaised, .layers = 2},
        Case{.edge = penumbra::CaptionEdgeStyle::kDepressed, .layers = 2}}) {
    penumbra::CaptionPreferences preferences;
    preferences.edge_style = test_case.edge;
    const auto glyphs =
        GlyphsOf(RunCaptions({cue}, 500000, Size{480, 270}, preferences));
    ASSERT_EQ(glyphs.size(), test_case.layers + 1)
        << static_cast<int>(test_case.edge);
    EXPECT_EQ(glyphs.back(), plain.front());
    for (std::size_t layer = 0; layer < test_case.layers; ++layer) {
      EXPECT_EQ(glyphs[layer].glyph, plain.front().glyph);
      EXPECT_NE(glyphs[layer].origin, plain.front().origin);
    }
  }
}

TEST_F(ComposeTest, EdgeColoursFollowTheTokensAndTheTextOpacity) {
  const auto cue = CaptionCue("A");
  penumbra::CaptionPreferences preferences;
  preferences.text_opacity = 0.5;
  preferences.edge_style = penumbra::CaptionEdgeStyle::kRaised;
  const auto raised =
      GlyphsOf(RunCaptions({cue}, 500000, Size{480, 270}, preferences));
  const Style style = style_;
  ASSERT_EQ(raised.size(), 3U);
  EXPECT_FLOAT_EQ(raised[0].color.red, style.text_primary.red);
  EXPECT_FLOAT_EQ(raised[1].color.red, style.scrim.red);
  EXPECT_FLOAT_EQ(raised[0].color.alpha, 0.5F);
  EXPECT_FLOAT_EQ(raised[1].color.alpha, 0.5F);
  EXPECT_LT(raised[0].origin.x, raised[2].origin.x);
  EXPECT_GT(raised[1].origin.x, raised[2].origin.x);
  preferences.edge_style = penumbra::CaptionEdgeStyle::kDepressed;
  const auto depressed =
      GlyphsOf(RunCaptions({cue}, 500000, Size{480, 270}, preferences));
  ASSERT_EQ(depressed.size(), 3U);
  EXPECT_FLOAT_EQ(depressed[0].color.red, style.scrim.red);
  EXPECT_FLOAT_EQ(depressed[1].color.red, style.text_primary.red);
}

TEST_F(ComposeTest, WindowPreferencesPaintABoxBehindTheCaptionBackground) {
  const auto cue = CaptionCue("A");
  const auto original = RunCaptions({cue}, 500000, Size{480, 270});
  ASSERT_EQ(CaptionBoxes(original).size(), 1U);

  penumbra::CaptionPreferences preferences;
  preferences.window_color =
      penumbra::CaptionColor{.red = 51, .green = 102, .blue = 153};
  EXPECT_EQ(RunCaptions({cue}, 500000, Size{480, 270}, preferences), original);

  preferences.window_opacity = 0;
  EXPECT_EQ(RunCaptions({cue}, 500000, Size{480, 270}, preferences), original);

  preferences.window_opacity = 0.5;
  const auto windowed = RunCaptions({cue}, 500000, Size{480, 270}, preferences);
  ASSERT_EQ(windowed.Commands().size(), original.Commands().size() + 1);
  const auto window = std::get<RoundedRectCommand>(windowed.Commands()[0]);
  const auto background = std::get<RoundedRectCommand>(windowed.Commands()[1]);
  EXPECT_EQ(background, std::get<RoundedRectCommand>(original.Commands()[0]));
  EXPECT_FLOAT_EQ(window.fill.red, 51.0F / 255.0F);
  EXPECT_FLOAT_EQ(window.fill.green, 102.0F / 255.0F);
  EXPECT_FLOAT_EQ(window.fill.blue, 153.0F / 255.0F);
  EXPECT_FLOAT_EQ(window.fill.alpha, 0.5F);
  EXPECT_LT(window.rect.x, background.rect.x);
  EXPECT_LT(window.rect.y, background.rect.y);
  EXPECT_GT(window.rect.Right(), background.rect.Right());
  EXPECT_GT(window.rect.Bottom(), background.rect.Bottom());
}

TEST_F(ComposeTest, WindowOpacityAloneUsesTheScrimColour) {
  const auto cue = CaptionCue("A");
  penumbra::CaptionPreferences preferences;
  preferences.window_opacity = 1;
  const auto list = RunCaptions({cue}, 500000, Size{480, 270}, preferences);
  const auto window = std::get<RoundedRectCommand>(list.Commands()[0]);
  const Style style = style_;
  EXPECT_FLOAT_EQ(window.fill.red, style.scrim.red);
  EXPECT_FLOAT_EQ(window.fill.green, style.scrim.green);
  EXPECT_FLOAT_EQ(window.fill.blue, style.scrim.blue);
  EXPECT_FLOAT_EQ(window.fill.alpha, 1.0F);
}

TEST_F(ComposeTest, RejectsAndLogsInvalidAndUnsafePreferences) {
  class CapturingSink final : public umbra::observability::Sink {
   public:
    void Write(const umbra::observability::LogRecord& record) override {
      messages.push_back(record.message);
    }
    std::vector<std::string> messages;
  };
  const auto sink = std::make_shared<CapturingSink>();
  umbra::observability::SetSink(sink);
  const auto cue = CaptionCue("A");
  const auto original = RunCaptions({cue}, 500000, Size{480, 270});
  for (const double value :
       {0.0, -1.0, std::numeric_limits<double>::quiet_NaN(),
        std::numeric_limits<double>::infinity(), 1e200}) {
    penumbra::CaptionPreferences preferences;
    preferences.font_size_scale = value;
    preferences.text_opacity = value;
    if (value == 0) {
      preferences.text_opacity = -1;
    }
    EXPECT_EQ(RunCaptions({cue}, 500000, Size{480, 270}, preferences),
              original);
  }
  umbra::observability::SetSink(nullptr);
  EXPECT_TRUE(std::ranges::any_of(sink->messages, [](const auto& message) {
    return message == "Invalid or unsupported caption font size scale";
  }));
  EXPECT_TRUE(std::ranges::any_of(sink->messages, [](const auto& message) {
    return message == "Invalid caption opacity preference";
  }));
  penumbra::CaptionPreferences supported;
  supported.font_size_scale = 4;
  const auto enlarged = RunCaptions({cue}, 500000, Size{480, 270}, supported);
  EXPECT_FLOAT_EQ(std::get<GlyphCommand>(enlarged.Commands()[1]).font_size,
                  std::get<GlyphCommand>(original.Commands()[1]).font_size * 4);
  auto oversized = cue;
  oversized.runs.front().font_size = std::numeric_limits<double>::max();
  const auto skipped =
      RunCaptions({oversized}, 500000, Size{480, 270}, supported);
  EXPECT_EQ(skipped.Size(), 1U);
}

TEST_F(ComposeTest, UsesSafeDefaultsForNonFiniteCueCoordinates) {
  for (const double value : {std::numeric_limits<double>::quiet_NaN(),
                             std::numeric_limits<double>::infinity(),
                             -std::numeric_limits<double>::infinity()}) {
    for (const bool snap : {true, false}) {
      auto cue = CaptionCue("A");
      cue.position = value;
      cue.size = value;
      cue.line = value;
      cue.line_auto = false;
      cue.snap_to_lines = snap;
      const DrawList list = RunCaptions({cue}, 500000, Size{480, 270});
      const std::vector<Rect> boxes = CaptionBoxes(list);
      ASSERT_EQ(boxes.size(), 1U);
      EXPECT_FLOAT_EQ(boxes[0].Centre().x, 240.0F);
      EXPECT_LE(boxes[0].width, 480.0F);
      EXPECT_GE(boxes[0].y, 0.0F);
      EXPECT_LE(boxes[0].Bottom(), 270.0F);
    }
  }
}

TEST_F(ComposeTest, WrapsLongTextWithinTheCueSize) {
  auto cue = CaptionCue(
      "A caption long enough to extend beyond the narrow cue box at the edge");
  cue.size = 25;
  const DrawList list = RunCaptions({cue}, 500000, Size{480, 270});
  const std::vector<Rect> boxes = CaptionBoxes(list);
  ASSERT_EQ(boxes.size(), 1U);
  EXPECT_LE(boxes[0].width, 120.0F);
  const Style style = style_;
  EXPECT_GT(boxes[0].height, 2 * style.font_caption);
  EXPECT_LE(boxes[0].Bottom(), 270.0F);
  EXPECT_LT(270.0F - boxes[0].Bottom(), style.font_caption + (2 * style.small));
  std::set<float> baselines;
  for (const DrawCommand& command : list.Commands()) {
    if (const auto* glyph = std::get_if<GlyphCommand>(&command)) {
      EXPECT_GE(glyph->origin.x, boxes[0].x);
      EXPECT_LE(glyph->origin.x, boxes[0].Right());
      baselines.insert(glyph->origin.y);
    } else {
      EXPECT_FALSE(std::holds_alternative<PushClipCommand>(command));
    }
  }
  EXPECT_GE(baselines.size(), 3U);
}

TEST_F(ComposeTest, KeepsDifferentCaptionRegionsIndependent) {
  auto first = CaptionCue("A");
  auto second = CaptionCue("B");
  first.region = "first";
  second.region = "second";
  const std::vector cues = {first, second};

  const DrawList list = RunCaptions(cues, 500000, Size{480, 270});
  const std::vector<Rect> boxes = CaptionBoxes(list);
  ASSERT_EQ(boxes.size(), 2U);
  EXPECT_FLOAT_EQ(boxes[0].y, boxes[1].y);
}

TEST_F(ComposeTest, TheSeekThumbFollowsTheExtrapolatedPlayhead) {
  Compute(testing::Playing, Size{480, 270});
  const std::int64_t base = snapshot_->seek_bar.playhead.anchor_us;
  EXPECT_EQ(ExtrapolatedPosition(snapshot_->seek_bar, base), 228'000'000);
  EXPECT_EQ(ExtrapolatedPosition(snapshot_->seek_bar, base + 2'000'000),
            230'000'000);
  EXPECT_EQ(ExtrapolatedPosition(snapshot_->seek_bar, base + 900'000'000'000),
            600'000'000);
  EXPECT_NEAR(PlayheadFraction(snapshot_->seek_bar, 300'000'000), 0.5, 1e-9);
}

TEST_F(ComposeTest, PositionsAdvanceAtDisplayRatesWithoutNewSnapshots) {
  Compute(testing::Playing, Size{480, 270});
  const std::int64_t base = snapshot_->seek_bar.playhead.anchor_us;
  std::int64_t previous = ExtrapolatedPosition(snapshot_->seek_bar, base);
  const std::int64_t frame_us = 1'000'000 / 144;
  for (int frame = 1; frame <= 144; ++frame) {
    const std::int64_t position =
        ExtrapolatedPosition(snapshot_->seek_bar, base + (frame * frame_us));
    EXPECT_GT(position, previous);
    previous = position;
  }
}

TEST_F(ComposeTest, TheErrorPanelAndSpinnerComeFromTheModes) {
  const DrawList error = Run(testing::Failed, 1.0F);
  EXPECT_NE(error.Describe().find("icon"), std::string::npos);
  EXPECT_NE(error.Describe().find("clip"), std::string::npos);
  const DrawList spinner = Run(testing::Buffering, 1.0F, 100'000);
  std::size_t dots = 0;
  for (const DrawCommand& command : spinner.Commands()) {
    if (const auto* box = std::get_if<RoundedRectCommand>(&command)) {
      if (box->rect.width == box->rect.height && box->rect.width < 20) {
        ++dots;
      }
    }
  }
  EXPECT_GE(dots, 8U);
}

TEST_F(ComposeTest, TheFocusedControlGetsARingInTheFocusToken) {
  const DrawList list = Run(testing::Focused, 1.0F);
  const Rgba ring = style_.focus_ring;
  int rings = 0;
  for (const DrawCommand& command : list.Commands()) {
    if (const auto* box = std::get_if<RoundedRectCommand>(&command)) {
      if (box->border_width > 0 && box->fill.alpha == 0 &&
          box->border == ring) {
        ++rings;
      }
    }
  }
  EXPECT_EQ(rings, 1);
}

umbra::ui::TrackCatalogue MenuTracks() {
  umbra::ui::TrackCatalogue tracks;
  tracks.audio = {
      {.id = "a-en", .label = "English", .language = "en", .selected = true},
      {.id = "a-es", .label = "", .language = "es", .selected = false}};
  tracks.quality = {
      {.id = "v0", .label = "", .height = 360, .bitrate_bps = 800'000},
      {.id = "v1", .label = "", .height = 720, .bitrate_bps = 2'500'000},
      {.id = "v2", .label = "", .height = 720, .bitrate_bps = 4'000'000}};
  return tracks;
}

void MenuOpen(umbra::ui::Harness& harness) {
  testing::Playing(harness);
  harness.Send(
      umbra::ui::SetMenu{.root = umbra::ui::BuildPlayerMenu(MenuTracks(), "")});
  harness.Send(umbra::ui::Activate{.id = umbra::ui::ControlId::kSettings});
}

void MenuInQuality(umbra::ui::Harness& harness) {
  MenuOpen(harness);
  harness.Send(umbra::ui::MenuPick{.index = 1});
}

TEST_F(LayoutTest, TheDefaultThemeLayoutMatchesTheBuiltInArrangement) {
  const Layout themed = Compute(testing::Playing, Size{480, 270});
  ASSERT_NE(theme_layout_, nullptr);
  EXPECT_EQ(theme_layout_->name, "two_row");
  theme_layout_ = nullptr;
  const Layout built_in = Compute(testing::Playing, Size{480, 270});
  EXPECT_EQ(themed.band, built_in.band);
  EXPECT_EQ(themed.time_box, built_in.time_box);
  EXPECT_EQ(themed.surfaces, built_in.surfaces);
  ASSERT_EQ(themed.controls.size(), built_in.controls.size());
  for (const ControlLayout& control : themed.controls) {
    const ControlLayout* other = built_in.Find(control.id);
    ASSERT_NE(other, nullptr);
    EXPECT_EQ(control.hit, other->hit);
  }
}

void WithSettings(umbra::ui::Harness& harness) {
  testing::Playing(harness);
  harness.Send(
      umbra::ui::SetMenu{.root = umbra::ui::BuildPlayerMenu(MenuTracks(), "")});
}

TEST_F(LayoutTest, TheTelevisionLayoutStacksProgressOverOneRowOfButtons) {
  theme_layout_ = testing::ExampleLayout("slate", "two_row_tv");
  const Layout layout = Compute(WithSettings, Size{960, 540});
  const ControlLayout* seek = layout.Find(umbra::ui::ControlId::kSeekBar);
  const ControlLayout* play = layout.Find(umbra::ui::ControlId::kPlayPause);
  const ControlLayout* settings = layout.Find(umbra::ui::ControlId::kSettings);
  ASSERT_NE(seek, nullptr);
  ASSERT_NE(play, nullptr);
  ASSERT_NE(settings, nullptr);
  ASSERT_TRUE(layout.time_box.has_value());
  EXPECT_FLOAT_EQ(seek->hit.Bottom(), play->hit.y);
  EXPECT_FLOAT_EQ(play->hit.y, settings->hit.y);
  EXPECT_LT(play->hit.Right(), layout.time_box->x);
  EXPECT_LT(layout.time_box->Right(), settings->hit.x);
}

TEST_F(LayoutTest, TheInlineLayoutPutsEveryItemOnOneRow) {
  theme_layout_ = testing::ExampleLayout("thread", "inline");
  time_mode_ = umbra::ui::TimeMode::kSplitRemaining;
  const Layout layout = Compute(testing::Playing, Size{960, 540});
  const ControlLayout* seek = layout.Find(umbra::ui::ControlId::kSeekBar);
  const ControlLayout* play = layout.Find(umbra::ui::ControlId::kPlayPause);
  const ControlLayout* fullscreen =
      layout.Find(umbra::ui::ControlId::kFullscreen);
  ASSERT_NE(seek, nullptr);
  ASSERT_NE(play, nullptr);
  ASSERT_NE(fullscreen, nullptr);
  ASSERT_TRUE(layout.time_box.has_value());
  ASSERT_TRUE(layout.secondary_time_box.has_value());
  EXPECT_FALSE(layout.combined_time);
  for (const ControlLayout& control : layout.controls) {
    EXPECT_FLOAT_EQ(control.hit.y, play->hit.y);
  }
  EXPECT_LT(play->hit.Right(), layout.time_box->x);
  EXPECT_LT(layout.time_box->Right(), seek->hit.x);
  EXPECT_LT(seek->hit.Right(), layout.secondary_time_box->x);
  EXPECT_LT(layout.secondary_time_box->Right(), fullscreen->hit.x);
}

TEST_F(LayoutTest, TheEdgeLayoutRunsProgressAlongTheBottomEdge) {
  theme_layout_ = testing::ExampleLayout("harbour", "edge");
  time_mode_ = umbra::ui::TimeMode::kRemaining;
  const Layout layout = Compute(testing::Playing, Size{960, 540});
  const ControlLayout* seek = layout.Find(umbra::ui::ControlId::kSeekBar);
  const ControlLayout* play = layout.Find(umbra::ui::ControlId::kPlayPause);
  ASSERT_NE(seek, nullptr);
  ASSERT_NE(play, nullptr);
  EXPECT_FLOAT_EQ(seek->hit.x, 0.0F);
  EXPECT_FLOAT_EQ(seek->hit.width, 960.0F);
  EXPECT_FLOAT_EQ(seek->track.Bottom(), 540.0F);
  EXPECT_LE(play->hit.Bottom(), seek->hit.y);
  EXPECT_TRUE(layout.combined_time);
  ASSERT_TRUE(layout.time_box.has_value());
  EXPECT_FALSE(layout.secondary_time_box.has_value());
}

TEST_F(LayoutTest, TheHybridLayoutSpreadsControlsOverFourRegions) {
  theme_layout_ = testing::ExampleLayout("harbour", "hybrid");
  const Layout layout = Compute(WithSettings, Size{480, 270});
  const ControlLayout* seek = layout.Find(umbra::ui::ControlId::kSeekBar);
  const ControlLayout* play = layout.Find(umbra::ui::ControlId::kPlayPause);
  const ControlLayout* settings = layout.Find(umbra::ui::ControlId::kSettings);
  const ControlLayout* mute = layout.Find(umbra::ui::ControlId::kMute);
  ASSERT_NE(seek, nullptr);
  ASSERT_NE(play, nullptr);
  ASSERT_NE(settings, nullptr);
  ASSERT_NE(mute, nullptr);
  EXPECT_NEAR(play->hit.Centre().x, 240.0F, 0.5F);
  EXPECT_NEAR(play->hit.Centre().y, 135.0F, 0.5F);
  EXPECT_LT(settings->hit.Bottom(), play->hit.y);
  EXPECT_GT(settings->hit.x, 240.0F);
  EXPECT_GT(mute->hit.y, play->hit.Bottom());
  EXPECT_LE(mute->hit.Bottom(), seek->hit.y);
}

void SkippableAdInPod(umbra::ui::Harness& harness) {
  harness.Prepare(true);
  harness.Send(umbra::ui::AdBreakStarted{.owner = umbra::ui::AdInputOwner::kUi,
                                         .skippable = true,
                                         .countdown_seconds = 7,
                                         .pod_index = 1,
                                         .pod_size = 3});
}

TEST_F(LayoutTest, TheAdStatusTextSitsAboveTheControlsInEveryLayout) {
  for (const auto& layout_under_test :
       {testing::DefaultTheme().layout,
        testing::ExampleLayout("thread", "inline"),
        testing::ExampleLayout("harbour", "edge")}) {
    theme_layout_ = layout_under_test;
    const Layout layout = Compute(SkippableAdInPod, Size{960, 540});
    SCOPED_TRACE(theme_layout_->name);
    ASSERT_TRUE(layout.ad_position.has_value());
    ASSERT_TRUE(layout.ad_countdown.has_value());
    ASSERT_FALSE(layout.controls.empty());
    for (const ControlLayout& control : layout.controls) {
      EXPECT_LE(layout.ad_position->origin.y, control.hit.y);
      EXPECT_LE(layout.ad_countdown->origin.y, control.hit.y);
      EXPECT_FALSE(layout.IntersectsProviderReserved(control.hit));
    }
  }
}

TEST(DesktopThemeTest, TheDefaultThemeServesTheDesktopClass) {
  const absl::StatusOr<DesktopTheme> theme = OpenDesktopTheme(ThemeRequest{});
  ASSERT_TRUE(theme.ok()) << theme.status();
  EXPECT_EQ(theme->id, "cat.lux.theme.classic");
  ASSERT_NE(theme->layout, nullptr);
  EXPECT_EQ(theme->layout->name, "two_row");
  EXPECT_TRUE(theme->diagnostics.empty());
  EXPECT_FALSE(theme->fell_back);
}

TEST(DesktopThemeTest, AnUnknownThemeOrLayoutFallsBackAndSaysWhy) {
  const absl::StatusOr<DesktopTheme> theme = OpenDesktopTheme(
      ThemeRequest{.id = "absent", .options = {}, .layout = "two_row_tv"});
  ASSERT_TRUE(theme.ok()) << theme.status();
  EXPECT_EQ(theme->id, "cat.lux.theme.classic");
  ASSERT_NE(theme->layout, nullptr);
  EXPECT_EQ(theme->layout->name, "two_row");
  EXPECT_EQ(theme->diagnostics.size(), 2U);
  EXPECT_TRUE(theme->fell_back);
}

TEST(TimeTextTest, EachModeChoosesWhatTheTwoItemsShow) {
  using umbra::ui::TimeMode;
  umbra::ui::SeekBarSection seek_bar;
  seek_bar.duration_known = true;
  seek_bar.duration_us = 100'000'000;
  const StringCatalogue english(Locale::kEnglish);
  const auto text = [&](TimeMode mode, TimeSide side, bool combined) {
    return TimeText(seek_bar, mode, side, combined, 25'000'000, english, false);
  };
  EXPECT_EQ(text(TimeMode::kElapsedTotal, TimeSide::kPrimary, true),
            "0:25 / 1:40");
  EXPECT_EQ(text(TimeMode::kElapsedTotal, TimeSide::kPrimary, false),
            "0:25 / 1:40");
  EXPECT_EQ(text(TimeMode::kElapsedTotal, TimeSide::kSecondary, false), "");
  EXPECT_EQ(text(TimeMode::kElapsedRemaining, TimeSide::kPrimary, true),
            "0:25 / -1:15");
  EXPECT_EQ(text(TimeMode::kSplitTotal, TimeSide::kPrimary, false), "0:25");
  EXPECT_EQ(text(TimeMode::kSplitTotal, TimeSide::kPrimary, true),
            "0:25 / 1:40");
  EXPECT_EQ(text(TimeMode::kSplitRemaining, TimeSide::kSecondary, false),
            "-1:15");
  EXPECT_EQ(text(TimeMode::kRemaining, TimeSide::kPrimary, false), "-1:15");
}

TEST_F(LayoutTest, NoMenuPanelIsPlacedWhileTheMenuIsClosed) {
  const Layout layout = Compute(testing::Playing, Size{480, 270});
  EXPECT_FALSE(layout.menu.has_value());
}

TEST_F(LayoutTest, TheMenuPanelSitsAboveTheBandAlignedToTheSettingsButton) {
  const Layout layout = Compute(MenuOpen, Size{480, 270});
  ASSERT_TRUE(layout.menu.has_value());
  const MenuLayout& menu = *layout.menu;
  const ControlLayout* settings = layout.Find(umbra::ui::ControlId::kSettings);
  ASSERT_NE(settings, nullptr);
  EXPECT_LE(menu.panel.Bottom(), layout.band.y);
  EXPECT_FLOAT_EQ(menu.panel.Right(), settings->hit.Right());
  EXPECT_GE(menu.panel.x, 0.0F);
  ASSERT_EQ(menu.rows.size(), 2U);
  const auto target = style_.target;
  for (const MenuRowLayout& row : menu.rows) {
    EXPECT_GE(row.hit.height, target);
    EXPECT_GE(row.hit.x, menu.panel.x);
    EXPECT_LE(row.hit.Right(), menu.panel.Right() + 0.001F);
    EXPECT_FALSE(row.header);
    EXPECT_TRUE(row.marker.has_value());
  }
  EXPECT_TRUE(menu.rows[0].highlighted);
  EXPECT_FALSE(menu.rows[1].highlighted);
  EXPECT_EQ(menu.rows[0].item, 0);
  EXPECT_EQ(menu.rows[1].item, 1);
  EXPECT_EQ(menu.rows[0].label.text, "Audio");
  ASSERT_TRUE(menu.rows[0].value.has_value());
  EXPECT_EQ(menu.rows[0].value->text, "English");
  EXPECT_EQ(menu.rows[1].value->text, "Auto");
}

TEST_F(LayoutTest, ASubmenuHasAPinnedBackRowAndMarksTheSelectedChoice) {
  const Layout layout = Compute(MenuInQuality, Size{480, 480});
  ASSERT_TRUE(layout.menu.has_value());
  const MenuLayout& menu = *layout.menu;
  ASSERT_EQ(menu.rows.size(), 5U);
  EXPECT_TRUE(menu.rows[0].header);
  EXPECT_EQ(menu.rows[0].item, -1);
  EXPECT_EQ(menu.rows[0].label.text, "Quality");
  EXPECT_TRUE(menu.rows[1].selected);
  EXPECT_TRUE(menu.rows[1].check.has_value());
  EXPECT_EQ(menu.rows[1].label.text, "Auto");
  EXPECT_FALSE(menu.rows[2].selected);
  EXPECT_FALSE(menu.rows[2].check.has_value());
  EXPECT_EQ(menu.rows[3].label.text, "720p (2.5 Mbps)");
  for (std::size_t index = 1; index < menu.rows.size(); ++index) {
    EXPECT_FALSE(menu.rows[index].marker.has_value());
    EXPECT_LT(menu.rows[index - 1].hit.y, menu.rows[index].hit.y);
  }
}

TEST_F(LayoutTest, ALongMenuScrollsAroundTheHighlightedRowInASmallWindow) {
  const Layout layout = Compute(
      [](umbra::ui::Harness& harness) {
        MenuInQuality(harness);
        harness.Send(
            umbra::ui::MenuNavigate{.direction = umbra::ui::Direction::kDown});
        harness.Send(
            umbra::ui::MenuNavigate{.direction = umbra::ui::Direction::kDown});
        harness.Send(
            umbra::ui::MenuNavigate{.direction = umbra::ui::Direction::kDown});
      },
      Size{480, 330});
  ASSERT_TRUE(layout.menu.has_value());
  const MenuLayout& menu = *layout.menu;
  EXPECT_GE(menu.panel.y, 0.0F);
  EXPECT_LE(menu.panel.Bottom(), layout.band.y);
  EXPECT_TRUE(menu.rows.front().header);
  const auto highlighted = std::ranges::find_if(
      menu.rows, [](const MenuRowLayout& row) { return row.highlighted; });
  ASSERT_NE(highlighted, menu.rows.end());
  EXPECT_EQ(highlighted->item, 3);
  EXPECT_LT(menu.rows.size(), 5U);
}

TEST_F(LayoutTest, TheMenuPanelStaysInsideAVeryNarrowWindow) {
  const Layout layout = Compute(MenuOpen, Size{160, 270});
  ASSERT_TRUE(layout.menu.has_value());
  EXPECT_GE(layout.menu->panel.x, 0.0F);
  EXPECT_LE(layout.menu->panel.Right(), 160.0F);
}

TEST_F(LayoutTest, TheMirroredMenuStartsAtTheRightEdgeOfEachRow) {
  const Layout ltr = Compute(MenuOpen, Size{480, 270});
  const Layout rtl =
      Compute(MenuOpen, Size{480, 270}, {}, Locale::kPseudoMirrored);
  ASSERT_TRUE(ltr.menu.has_value());
  ASSERT_TRUE(rtl.menu.has_value());
  const MenuRowLayout& row = rtl.menu->rows[0];
  EXPECT_GT(row.label.origin.x,
            rtl.menu->panel.Centre().x - row.label.shaped.advance);
  EXPECT_LT(rtl.menu->rows[0].marker->origin.x, row.label.origin.x);
  EXPECT_GT(ltr.menu->rows[0].marker->origin.x,
            ltr.menu->rows[0].label.origin.x);
}

TEST_F(LayoutTest, NoMenuIsPlacedDuringAnAdBreak) {
  const Layout layout = Compute(
      [](umbra::ui::Harness& harness) {
        MenuOpen(harness);
        harness.Send(umbra::ui::AdBreakStarted{});
      },
      Size{480, 270});
  EXPECT_FALSE(layout.menu.has_value());
}

void PlayingWithHiddenControls(umbra::ui::Harness& harness) {
  testing::Playing(harness);
  harness.Send(umbra::ui::Intent{umbra::ui::HideControls{}});
}

class ProgressTrackTest : public ComposeTest {
 protected:
  struct TrackParts {
    bool track = false;
    bool buffered = false;
    bool played = false;
    bool knob = false;
    friend bool operator==(const TrackParts&, const TrackParts&) = default;
  };

  void Configure(umbra::ui::ProgressRest rest, umbra::ui::ProgressKnob knob,
                 umbra::ui::ProgressWake wake, umbra::ui::IdleMode idle) {
    configure_ = [=](umbra::ui::UiConfig& config) {
      config.progress_rest = rest;
      config.progress_knob = knob;
      config.progress_wake = wake;
      config.controls_idle = idle;
    };
  }

  [[nodiscard]] TrackParts Parts(const DrawList& list) const {
    TrackParts parts;
    const ControlLayout* seek = layout_.Find(umbra::ui::ControlId::kSeekBar);
    if (seek == nullptr) {
      return parts;
    }
    for (const DrawCommand& command : list.Commands()) {
      const auto* box = std::get_if<RoundedRectCommand>(&command);
      if (box == nullptr) {
        continue;
      }
      const bool on_track = box->rect.y == seek->track.y &&
                            box->rect.height == seek->track.height;
      parts.track |= on_track && box->fill == style_.track;
      parts.buffered |= on_track && box->fill == style_.buffered;
      parts.played |= on_track && box->fill == style_.played;
      parts.knob |= box->rect.width == style_.medium &&
                    box->rect.height == style_.medium &&
                    box->rect.Centre().y == seek->track.Centre().y &&
                    box->fill == style_.accent;
    }
    return parts;
  }
};

TEST_F(ProgressTrackTest, ARestingTrackFollowsTheRestLook) {
  struct Case {
    umbra::ui::ProgressRest rest = umbra::ui::ProgressRest::kHidden;
    TrackParts expected;
  };
  const std::array<Case, 3> cases{
      {{.rest = umbra::ui::ProgressRest::kHidden, .expected = {}},
       {.rest = umbra::ui::ProgressRest::kLine,
        .expected = {.track = true, .played = true}},
       {.rest = umbra::ui::ProgressRest::kBuffered,
        .expected = {.track = true, .buffered = true, .played = true}}}};
  for (const Case& entry : cases) {
    Configure(entry.rest, umbra::ui::ProgressKnob::kAwake,
              umbra::ui::ProgressWake::kHover, umbra::ui::IdleMode::kHidden);
    const DrawList list = Run(testing::Playing, 1.0F);
    EXPECT_EQ(Parts(list), entry.expected) << static_cast<int>(entry.rest);
  }
}

TEST_F(ProgressTrackTest, AnAwakeTrackShowsEveryPart) {
  Configure(umbra::ui::ProgressRest::kHidden, umbra::ui::ProgressKnob::kAwake,
            umbra::ui::ProgressWake::kAlways, umbra::ui::IdleMode::kHidden);
  const DrawList list = Run(testing::Playing, 1.0F);
  EXPECT_EQ(
      Parts(list),
      (TrackParts{
          .track = true, .buffered = true, .played = true, .knob = true}));
}

TEST_F(ProgressTrackTest, TheKnobSettingDecidesTheKnob) {
  const auto knob = [this](umbra::ui::ProgressKnob setting,
                           umbra::ui::ProgressWake wake) {
    Configure(umbra::ui::ProgressRest::kBuffered, setting, wake,
              umbra::ui::IdleMode::kHidden);
    const DrawList list = Run(testing::Playing, 1.0F);
    return Parts(list).knob;
  };
  using umbra::ui::ProgressKnob;
  using umbra::ui::ProgressWake;
  EXPECT_TRUE(knob(ProgressKnob::kAlways, ProgressWake::kHover));
  EXPECT_FALSE(knob(ProgressKnob::kAwake, ProgressWake::kHover));
  EXPECT_FALSE(knob(ProgressKnob::kNever, ProgressWake::kAlways));
}

TEST_F(ProgressTrackTest, AnIdleTrackStaysWhenTheControlsHide) {
  Configure(umbra::ui::ProgressRest::kLine, umbra::ui::ProgressKnob::kAwake,
            umbra::ui::ProgressWake::kHover, umbra::ui::IdleMode::kProgress);
  const DrawList list = Run(PlayingWithHiddenControls, 0.0F);
  ASSERT_NE(layout_.Find(umbra::ui::ControlId::kSeekBar), nullptr);
  EXPECT_EQ(layout_.Find(umbra::ui::ControlId::kPlayPause), nullptr);
  EXPECT_FALSE(layout_.time_box.has_value());
  EXPECT_EQ(Parts(list), (TrackParts{.track = true, .played = true}));
}

TEST_F(ProgressTrackTest, AHiddenIdleStateDropsTheTrackWithTheControls) {
  Configure(umbra::ui::ProgressRest::kLine, umbra::ui::ProgressKnob::kAlways,
            umbra::ui::ProgressWake::kAlways, umbra::ui::IdleMode::kHidden);
  const DrawList list = Run(PlayingWithHiddenControls, 0.0F);
  EXPECT_EQ(layout_.Find(umbra::ui::ControlId::kSeekBar), nullptr);
  EXPECT_TRUE(list.Empty()) << list.Describe();
}

template <typename T>
const T* IntentOf(const std::vector<umbra::ui::Input>& inputs) {
  for (const umbra::ui::Input& input : inputs) {
    if (const auto* intent = std::get_if<umbra::ui::Intent>(&input)) {
      if (const T* found = std::get_if<T>(intent)) {
        return found;
      }
    }
  }
  return nullptr;
}

TEST_F(ProgressTrackTest, ThePointerReportsItsDistanceFromTheTrack) {
  const Layout layout = Compute(testing::Playing, Size{480, 270});
  const ControlLayout* seek = layout.Find(umbra::ui::ControlId::kSeekBar);
  ASSERT_NE(seek, nullptr);
  InputTranslator translator;
  const auto distance = [&](float x, float y) -> std::optional<double> {
    SDL_Event event{};
    event.type = SDL_EVENT_MOUSE_MOTION;
    event.motion.x = x;
    event.motion.y = y;
    const auto inputs = translator.Translate(event, layout, true);
    const auto* track = IntentOf<umbra::ui::PointerTrackDistance>(inputs);
    return track == nullptr ? std::nullopt
                            : std::optional<double>(track->distance_px);
  };
  const Point centre = seek->track.Centre();
  EXPECT_EQ(distance(centre.x, centre.y), 0.0);
  EXPECT_EQ(distance(centre.x, seek->hit.y), 0.0);
  EXPECT_EQ(distance(centre.x, seek->track.y - 100), 100.0);
  SDL_Event leave{};
  leave.type = SDL_EVENT_WINDOW_MOUSE_LEAVE;
  const auto inputs = translator.Translate(leave, layout, true);
  EXPECT_NE(IntentOf<umbra::ui::PointerLeft>(inputs), nullptr);
}

class MenuInputTest : public LayoutTest {
 protected:
  std::vector<umbra::ui::Input> Click(Point point,
                                      InputTranslator& translator) {
    SDL_Event event{};
    event.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    event.button.button = SDL_BUTTON_LEFT;
    event.button.x = point.x;
    event.button.y = point.y;
    std::vector<umbra::ui::Input> all =
        translator.Translate(event, layout_, true);
    event.type = SDL_EVENT_MOUSE_BUTTON_UP;
    for (umbra::ui::Input& input : translator.Translate(event, layout_, true)) {
      all.push_back(std::move(input));
    }
    return all;
  }

  template <typename T>
  static std::size_t Count(const std::vector<umbra::ui::Input>& inputs) {
    std::size_t count = 0;
    for (const umbra::ui::Input& input : inputs) {
      const auto* intent = std::get_if<umbra::ui::Intent>(&input);
      if (intent != nullptr && std::holds_alternative<T>(*intent)) {
        ++count;
      }
    }
    return count;
  }

  template <typename T>
  static const T* First(const std::vector<umbra::ui::Input>& inputs) {
    for (const umbra::ui::Input& input : inputs) {
      const auto* intent = std::get_if<umbra::ui::Intent>(&input);
      if (intent != nullptr) {
        if (const auto* found = std::get_if<T>(intent)) {
          return found;
        }
      }
    }
    return nullptr;
  }

  Layout layout_;
};

TEST_F(MenuInputTest, ClickingARowPicksItAndNothingElseHappens) {
  layout_ = Compute(MenuOpen, Size{480, 270});
  InputTranslator translator;
  const auto inputs = Click(layout_.menu->rows[1].hit.Centre(), translator);
  const auto* pick = First<umbra::ui::MenuPick>(inputs);
  ASSERT_NE(pick, nullptr);
  EXPECT_EQ(pick->index, 1U);
  EXPECT_EQ(Count<umbra::ui::TogglePlay>(inputs), 0U);
  EXPECT_EQ(Count<umbra::ui::OpenMenu>(inputs), 0U);
}

TEST_F(MenuInputTest, ClickingTheBackRowStepsOutOfTheSubmenu) {
  layout_ = Compute(MenuInQuality, Size{480, 270});
  InputTranslator translator;
  const auto inputs = Click(layout_.menu->rows[0].hit.Centre(), translator);
  EXPECT_EQ(Count<umbra::ui::MenuBack>(inputs), 1U);
  EXPECT_EQ(Count<umbra::ui::MenuPick>(inputs), 0U);
}

TEST_F(MenuInputTest, APressThatLeavesTheRowBeforeReleaseDoesNotPick) {
  layout_ = Compute(MenuOpen, Size{480, 270});
  InputTranslator translator;
  SDL_Event event{};
  event.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
  event.button.button = SDL_BUTTON_LEFT;
  const Point first = layout_.menu->rows[0].hit.Centre();
  const Point second = layout_.menu->rows[1].hit.Centre();
  event.button.x = first.x;
  event.button.y = first.y;
  static_cast<void>(translator.Translate(event, layout_, true));
  event.type = SDL_EVENT_MOUSE_BUTTON_UP;
  event.button.x = second.x;
  event.button.y = second.y;
  EXPECT_EQ(
      Count<umbra::ui::MenuPick>(translator.Translate(event, layout_, true)),
      0U);
}

TEST_F(MenuInputTest,
       ClickingTheVideoOutsideThePanelClosesTheMenuWithoutPausing) {
  layout_ = Compute(MenuOpen, Size{480, 270});
  InputTranslator translator;
  const auto inputs = Click(Point{20, 20}, translator);
  EXPECT_EQ(Count<umbra::ui::OpenMenu>(inputs), 1U);
  EXPECT_EQ(Count<umbra::ui::TogglePlay>(inputs), 0U);
}

TEST_F(MenuInputTest, ClickingAControlWithTheMenuOpenStillActivatesTheControl) {
  layout_ = Compute(MenuOpen, Size{480, 270});
  InputTranslator translator;
  const ControlLayout* mute = layout_.Find(umbra::ui::ControlId::kMute);
  ASSERT_NE(mute, nullptr);
  const auto inputs = Click(mute->hit.Centre(), translator);
  const auto* activate = First<umbra::ui::Activate>(inputs);
  ASSERT_NE(activate, nullptr);
  EXPECT_EQ(activate->id, umbra::ui::ControlId::kMute);
  EXPECT_EQ(Count<umbra::ui::OpenMenu>(inputs), 0U);
}

TEST_F(MenuInputTest, HoveringARowTracksItAndLeavingClearsIt) {
  layout_ = Compute(MenuOpen, Size{480, 270});
  InputTranslator translator;
  SDL_Event event{};
  event.type = SDL_EVENT_MOUSE_MOTION;
  const Point over = layout_.menu->rows[1].hit.Centre();
  event.motion.x = over.x;
  event.motion.y = over.y;
  static_cast<void>(translator.Translate(event, layout_, true));
  EXPECT_EQ(translator.GetInteraction().menu_row,
            std::optional<std::size_t>(1));
  EXPECT_FALSE(translator.GetInteraction().hover.has_value());
  event.motion.x = 5;
  event.motion.y = 5;
  static_cast<void>(translator.Translate(event, layout_, true));
  EXPECT_FALSE(translator.GetInteraction().menu_row.has_value());
}

TEST_F(MenuInputTest, TheWheelOverThePanelMovesTheHighlightInsteadOfTheVolume) {
  layout_ = Compute(MenuOpen, Size{480, 270});
  InputTranslator translator;
  SDL_Event event{};
  event.type = SDL_EVENT_MOUSE_WHEEL;
  const Point over = layout_.menu->rows[0].hit.Centre();
  event.wheel.mouse_x = over.x;
  event.wheel.mouse_y = over.y;
  event.wheel.y = -1;
  auto inputs = translator.Translate(event, layout_, true);
  const auto* navigate = First<umbra::ui::MenuNavigate>(inputs);
  ASSERT_NE(navigate, nullptr);
  EXPECT_EQ(navigate->direction, umbra::ui::Direction::kDown);
  EXPECT_EQ(Count<umbra::ui::VolumeSteps>(inputs), 0U);
  event.wheel.mouse_x = 5;
  event.wheel.mouse_y = 5;
  inputs = translator.Translate(event, layout_, true);
  EXPECT_EQ(Count<umbra::ui::VolumeSteps>(inputs), 1U);
}

TEST_F(MenuInputTest, ClicksReachThePlayerMenuEndToEnd) {
  harness_ = std::make_unique<umbra::ui::Harness>();
  MenuOpen(*harness_);
  snapshot_ = harness_->Snapshot();
  style_ = testing::ThemeStyle();
  catalogue_ = StringCatalogue{};
  LayoutInput input;
  input.viewport = Size{480, 480};
  input.view_model = snapshot_.get();
  input.style = &style_;
  input.shaper = &Shaper();
  input.catalogue = &catalogue_;
  layout_ = ComputeLayout(input);
  InputTranslator translator;
  for (const umbra::ui::Input& click :
       Click(layout_.menu->rows[0].hit.Centre(), translator)) {
    harness_->Send(std::get<umbra::ui::Intent>(click));
  }
  ASSERT_EQ(harness_->Snapshot()->menu.path, std::vector<std::uint32_t>{0});
  snapshot_ = harness_->Snapshot();
  input.view_model = snapshot_.get();
  layout_ = ComputeLayout(input);
  ASSERT_TRUE(layout_.menu.has_value());
  ASSERT_EQ(layout_.menu->rows.size(), 3U);
  for (const umbra::ui::Input& click :
       Click(layout_.menu->rows[2].hit.Centre(), translator)) {
    harness_->Send(std::get<umbra::ui::Intent>(click));
  }
  const auto effects = harness_->Effects();
  const auto choice = std::ranges::find_if(
      effects, [](const umbra::ui::SequencedEffect& effect) {
        return std::holds_alternative<umbra::ui::MenuChoice>(effect.effect);
      });
  ASSERT_NE(choice, effects.end());
  EXPECT_EQ(std::get<umbra::ui::MenuChoice>(choice->effect).item_id,
            "audio:a-es");
  EXPECT_FALSE(harness_->Snapshot()->menu.open);
}

TEST_F(ComposeTest, TheMenuPanelAndItsRowsArePainted) {
  const DrawList list = Run(MenuOpen, 1.0F);
  const Style style = style_;
  ASSERT_TRUE(layout_.menu.has_value());
  bool panel = false;
  std::size_t glyphs = 0;
  for (const DrawCommand& command : list.Commands()) {
    if (const auto* box = std::get_if<RoundedRectCommand>(&command)) {
      if (box->rect == layout_.menu->panel) {
        panel = true;
        EXPECT_EQ(box->fill, style.elevated);
        EXPECT_EQ(box->border, style.border);
      }
    }
    if (std::holds_alternative<GlyphCommand>(command)) {
      ++glyphs;
    }
  }
  EXPECT_TRUE(panel);
  EXPECT_GT(glyphs, 10U);
  const DrawList closed = Run(testing::Playing, 1.0F);
  EXPECT_LT(closed.Size(), list.Size());
}

TEST_F(ComposeTest, TheSelectedChoiceGetsAnAccentDotAndTheHoverRowAFill) {
  layout_ = Compute(MenuInQuality, Size{480, 480});
  ASSERT_TRUE(layout_.menu.has_value());
  const Style style = style_;
  FrameInput input;
  input.view_model = snapshot_.get();
  input.layout = &layout_;
  input.style = &style_;
  input.shaper = &Shaper();
  input.catalogue = &catalogue_;
  input.chrome_alpha = 1.0F;
  input.interaction.menu_row = 2;
  const DrawList list = Compose(input);
  std::size_t dots = 0;
  bool hover_fill = false;
  for (const DrawCommand& command : list.Commands()) {
    if (const auto* icon = std::get_if<IconCommand>(&command)) {
      if (icon->icon == IconId::kDot && icon->color == style.accent) {
        ++dots;
      }
    }
    if (const auto* box = std::get_if<RoundedRectCommand>(&command)) {
      if (box->fill == style.hover.background &&
          layout_.menu->rows[2].hit.Inflated(-style.tight) == box->rect) {
        hover_fill = true;
      }
    }
  }
  EXPECT_EQ(dots, 1U);
  EXPECT_TRUE(hover_fill);
}

TEST_F(ComposeTest, TheMenuFadesWithTheChrome) {
  const DrawList list = Run(MenuOpen, 0.5F);
  const Style style = style_;
  bool faded_panel = false;
  for (const DrawCommand& command : list.Commands()) {
    if (const auto* box = std::get_if<RoundedRectCommand>(&command)) {
      if (layout_.menu.has_value() && box->rect == layout_.menu->panel) {
        faded_panel = box->fill == Scaled(style.elevated, 0.5F);
      }
    }
  }
  EXPECT_TRUE(faded_panel);
}

class OverlayBuilderTest : public ::testing::Test {
 protected:
  static std::shared_ptr<UiOverlayBuilder> MakeBuilder(int atlas_size = 256) {
    const std::shared_ptr<const FontFace> face =
        *FontFace::Create(EmbeddedFontData());
    return *UiOverlayBuilder::Create(face, atlas_size);
  }

  static std::uint32_t GlyphOf(char letter) {
    const ShapedText shaped =
        Shaper().Shape(std::string(1, letter), TextDirection::kLeftToRight);
    return shaped.glyphs.front().glyph;
  }

  static DrawList TextList(char letter, float size) {
    DrawList list;
    list.DrawGlyph(GlyphOf(letter), Point{10.0F, 40.0F}, size,
                   Rgba{1.0F, 1.0F, 1.0F, 1.0F});
    return list;
  }

  static penumbra::desktop::OverlayTargetInfo Target(float density = 1.0F) {
    return penumbra::desktop::OverlayTargetInfo{
        .pixels = penumbra::desktop::PixelSize{.width = 200, .height = 100},
        .pixel_density = density};
  }

  static const penumbra::desktop::OverlayAtlasUpdate* Find(
      const penumbra::desktop::OverlayFrame& frame,
      penumbra::desktop::OverlayAtlas atlas) {
    for (const penumbra::desktop::OverlayAtlasUpdate& update :
         frame.atlas_updates) {
      if (update.atlas == atlas) {
        return &update;
      }
    }
    return nullptr;
  }
};

TEST_F(OverlayBuilderTest,
       KeepsFaceLocalGlyphIdsSeparateUntilTheSourceChanges) {
  const auto fonts = std::make_shared<const CaptionFonts>(InterAttachment());
  const auto* face = fonts->Match("Inter", false, false);
  ASSERT_NE(face, nullptr);
  auto builder = MakeBuilder();
  DrawList list = TextList('A', 20.0F);
  list.DrawGlyph(GlyphOf('A'), Point{50, 40}, 20, Rgba{1, 1, 1, 1}, face->id);
  builder->SetDrawList(std::move(list), fonts);
  ASSERT_TRUE(builder->BuildOverlay(Target()).ok());
  EXPECT_EQ(builder->AtlasGlyphCount(), 2U);
  builder->SetDrawList(TextList('A', 20.0F));
  ASSERT_TRUE(builder->BuildOverlay(Target()).ok());
  EXPECT_EQ(builder->AtlasGlyphCount(), 1U);
}

TEST_F(OverlayBuilderTest, UsesBundledMissingGlyphWhenAnAttachedOutlineFails) {
  const auto fonts = std::make_shared<const CaptionFonts>(InterAttachment());
  const auto* face = fonts->Match("Inter", false, false);
  ASSERT_NE(face, nullptr);
  auto builder = MakeBuilder();
  DrawList list = TextList('H', 20.0F);
  list.DrawGlyph(std::numeric_limits<std::uint32_t>::max(), Point{50, 40}, 20,
                 Rgba{1, 1, 1, 1}, face->id);
  builder->SetDrawList(std::move(list), fonts);
  for (int frame = 0; frame < 2; ++frame) {
    auto overlay = builder->BuildOverlay(Target());
    ASSERT_TRUE(overlay.ok());
    EXPECT_EQ(overlay->vertices.size(), 12U);
    EXPECT_EQ(builder->AtlasGlyphCount(), 3U);
  }
  EXPECT_TRUE(face->reported_invalid_outline);
}

TEST_F(OverlayBuilderTest, RequiresAFontAndAPositiveAtlas) {
  EXPECT_FALSE(UiOverlayBuilder::Create(nullptr).ok());
  const std::shared_ptr<const FontFace> face =
      *FontFace::Create(EmbeddedFontData());
  EXPECT_FALSE(UiOverlayBuilder::Create(face, 0).ok());
}

TEST_F(OverlayBuilderTest, BuildsOneTrianglePairPerShape) {
  auto builder = MakeBuilder();
  DrawList list;
  list.FillRoundedRect(Rect{10.0F, 10.0F, 50.0F, 20.0F}, 4.0F,
                       Rgba{0.1F, 0.2F, 0.3F, 1.0F});
  list.DrawIcon(Rect{70.0F, 10.0F, 20.0F, 20.0F}, IconId::kPlay,
                Rgba{1.0F, 1.0F, 1.0F, 1.0F});
  builder->SetDrawList(list);
  const auto frame = builder->BuildOverlay(Target());
  ASSERT_TRUE(frame.ok());
  EXPECT_EQ(frame->vertices.size(), 12U);
  ASSERT_EQ(frame->batches.size(), 1U);
  EXPECT_EQ(frame->batches.front().first_vertex, 0U);
  EXPECT_EQ(frame->batches.front().vertex_count, 12U);
  EXPECT_EQ(frame->batches.front().scissor,
            (penumbra::desktop::PixelRect{0, 0, 200, 100}));
  EXPECT_TRUE(penumbra::desktop::ValidateOverlayFrame(*frame, Target()).ok());
}

TEST_F(OverlayBuilderTest, ADrawingWithoutASpareCellIsNotReplacedByItsIcon) {
  const absl::StatusOr<umbra::theme::SvgIcon> drawing =
      umbra::theme::ReadSvgIcon(
          "<svg viewBox=\"0 0 24 24\"><path d=\"M 0 0 L 24 0 L 24 24 "
          "Z\"/></svg>");
  ASSERT_TRUE(drawing.ok());
  const auto shape = std::make_shared<const umbra::theme::SvgIcon>(*drawing);
  const Rect box{70.0F, 10.0F, 20.0F, 20.0F};
  const Rgba white{1.0F, 1.0F, 1.0F, 1.0F};
  DrawList list;
  for (int cell = 1; cell < kAnimationCells; ++cell) {
    list.DrawShape(box, IconId::kPlay, shape, white,
                   ShapeCells{.needed = 1, .stands_in = false});
  }
  list.DrawShape(box, IconId::kPlay, shape, white,
                 ShapeCells{.needed = 2, .stands_in = true});
  list.DrawShape(box, IconId::kPlay, shape, white,
                 ShapeCells{.needed = 0, .stands_in = false});
  list.DrawShape(box, IconId::kPlay, shape, white,
                 ShapeCells{.needed = 1, .stands_in = false});
  list.DrawShape(box, IconId::kPlay, shape, white,
                 ShapeCells{.needed = 1, .stands_in = false});
  auto builder = MakeBuilder();
  builder->SetDrawList(std::move(list));
  const auto frame = builder->BuildOverlay(Target());
  ASSERT_TRUE(frame.ok());
  constexpr std::size_t kVerticesPerQuad = 6;
  EXPECT_EQ(frame->vertices.size(), (kAnimationCells + 1) * kVerticesPerQuad);
}

TEST_F(OverlayBuilderTest, ScalesGeometryByThePixelDensity) {
  auto builder = MakeBuilder();
  DrawList list;
  list.FillRoundedRect(Rect{10.0F, 10.0F, 50.0F, 20.0F}, 4.0F,
                       Rgba{1.0F, 1.0F, 1.0F, 1.0F});
  builder->SetDrawList(list);
  const auto frame = builder->BuildOverlay(Target(2.0F));
  ASSERT_TRUE(frame.ok());
  ASSERT_FALSE(frame->vertices.empty());
  EXPECT_FLOAT_EQ(frame->vertices.front().half_width, 50.0F);
  EXPECT_FLOAT_EQ(frame->vertices.front().half_height, 20.0F);
  EXPECT_FLOAT_EQ(frame->vertices.front().radius, 8.0F);
}

GlassCommand GlassAt(const Rect& rect, float opacity) {
  GlassCommand glass;
  glass.rect = rect;
  glass.opacity = opacity;
  return glass;
}

std::span<const penumbra::desktop::OverlayVertex> LayerOf(
    const penumbra::desktop::OverlayFrame& frame,
    const penumbra::desktop::OverlayVertexRange& layer) {
  return frame.vertices.subspan(layer.first_vertex, layer.vertex_count);
}

void ExpectSameQuad(std::span<const penumbra::desktop::OverlayVertex> actual,
                    std::span<const penumbra::desktop::OverlayVertex> wanted) {
  ASSERT_EQ(actual.size(), wanted.size());
  for (std::size_t index = 0; index < actual.size(); ++index) {
    SCOPED_TRACE(index);
    const penumbra::desktop::OverlayVertex& vertex = actual[index];
    const penumbra::desktop::OverlayVertex& other = wanted[index];
    EXPECT_FLOAT_EQ(vertex.x, other.x);
    EXPECT_FLOAT_EQ(vertex.y, other.y);
    EXPECT_FLOAT_EQ(vertex.red, other.red);
    EXPECT_FLOAT_EQ(vertex.green, other.green);
    EXPECT_FLOAT_EQ(vertex.blue, other.blue);
    EXPECT_FLOAT_EQ(vertex.alpha, other.alpha);
    EXPECT_FLOAT_EQ(vertex.half_width, other.half_width);
    EXPECT_FLOAT_EQ(vertex.half_height, other.half_height);
    EXPECT_FLOAT_EQ(vertex.radius, other.radius);
    EXPECT_FLOAT_EQ(vertex.local_x, other.local_x);
    EXPECT_FLOAT_EQ(vertex.local_y, other.local_y);
    EXPECT_FLOAT_EQ(vertex.kind, other.kind);
  }
}

TEST_F(OverlayBuilderTest, PlacesGlassInTargetPixels) {
  auto builder = MakeBuilder();
  GlassCommand surface = GlassAt(Rect{10.0F, 20.0F, 40.0F, 10.0F}, 0.5F);
  surface.blur_radius = 5.0F;
  surface.tint = Rgba{1, 0, 0, 0.25F};
  surface.fallback = Rgba{0, 1, 0, 1};
  DrawList list;
  list.DrawGlass(surface);
  list.DrawGlass(GlassAt(Rect{300.0F, 0.0F, 10.0F, 10.0F}, 1.0F));
  builder->SetDrawList(list);
  const auto frame = builder->BuildOverlay(Target(2.0F));
  ASSERT_TRUE(frame.ok());
  ASSERT_EQ(frame->glass.size(), 1U);
  const penumbra::desktop::OverlayGlass& glass = frame->glass.front();
  EXPECT_EQ(glass.box, (penumbra::desktop::PixelRect{20, 40, 80, 20}));
  EXPECT_EQ(glass.scissor, (penumbra::desktop::PixelRect{0, 0, 200, 100}));
  EXPECT_FLOAT_EQ(glass.filter.blur_percent, 50.0F);
  EXPECT_FLOAT_EQ(glass.opacity, 0.5F);
  EXPECT_TRUE(frame->batches.empty());

  const auto backdrop = LayerOf(*frame, glass.backdrop);
  ASSERT_EQ(backdrop.size(), 6U);
  for (const penumbra::desktop::OverlayVertex& vertex : backdrop) {
    EXPECT_FLOAT_EQ(vertex.kind, 3.0F);
    EXPECT_FLOAT_EQ(vertex.alpha, 1.0F);
    EXPECT_TRUE(vertex.x == 20.0F || vertex.x == 100.0F) << vertex.x;
    EXPECT_TRUE(vertex.y == 40.0F || vertex.y == 60.0F) << vertex.y;
    EXPECT_FLOAT_EQ(vertex.u, vertex.x == 20.0F ? 0.0F : 1.0F);
    EXPECT_FLOAT_EQ(vertex.v, vertex.y == 40.0F ? 0.0F : 1.0F);
  }
  const auto tint = LayerOf(*frame, glass.tint);
  ASSERT_EQ(tint.size(), 6U);
  EXPECT_FLOAT_EQ(tint.front().red, 1.0F);
  EXPECT_FLOAT_EQ(tint.front().alpha, 0.125F);
  const auto fallback = LayerOf(*frame, glass.fallback);
  ASSERT_EQ(fallback.size(), 6U);
  EXPECT_FLOAT_EQ(fallback.front().green, 1.0F);
  EXPECT_FLOAT_EQ(fallback.front().alpha, 0.5F);
  EXPECT_TRUE(
      penumbra::desktop::ValidateOverlayFrame(*frame, Target(2.0F)).ok());
}

TEST_F(OverlayBuilderTest, AGlassSurfaceWithoutATintDrawsNoTintLayer) {
  auto builder = MakeBuilder();
  GlassCommand surface = GlassAt(Rect{10.0F, 20.0F, 40.0F, 10.0F}, 1.0F);
  surface.fallback = Rgba{0, 1, 0, 1};
  DrawList list;
  list.DrawGlass(surface);
  builder->SetDrawList(list);
  const auto frame = builder->BuildOverlay(Target());
  ASSERT_TRUE(frame.ok());
  ASSERT_EQ(frame->glass.size(), 1U);
  EXPECT_TRUE(frame->glass.front().tint.Empty());
  EXPECT_EQ(frame->glass.front().backdrop.vertex_count, 6U);
  EXPECT_EQ(frame->glass.front().fallback.vertex_count, 6U);
  EXPECT_TRUE(penumbra::desktop::ValidateOverlayFrame(*frame, Target()).ok());
}

TEST_F(OverlayBuilderTest, MovesAndFadesGlassWithItsRegion) {
  auto builder = MakeBuilder();
  DrawList list;
  list.PushMotion(Affine{.a = 1, .b = 0, .c = 0, .d = 1, .e = 5, .f = 10},
                  0.5F);
  GlassCommand surface = GlassAt(Rect{10.0F, 10.0F, 40.0F, 20.0F}, 0.5F);
  surface.fallback = Rgba{0, 1, 0, 1};
  list.DrawGlass(surface);
  list.PopMotion();
  builder->SetDrawList(list);
  const auto frame = builder->BuildOverlay(Target(2.0F));
  ASSERT_TRUE(frame.ok());
  ASSERT_EQ(frame->glass.size(), 1U);
  EXPECT_EQ(frame->glass.front().box,
            (penumbra::desktop::PixelRect{30, 40, 80, 40}));
  EXPECT_FLOAT_EQ(frame->glass.front().opacity, 0.25F);
  const auto fallback = LayerOf(*frame, frame->glass.front().fallback);
  ASSERT_EQ(fallback.size(), 6U);
  EXPECT_FLOAT_EQ(fallback.front().alpha, 0.25F);
}

TEST_F(OverlayBuilderTest, TurnsGlassWithItsRegionInsteadOfItsBounds) {
  const float turn = std::numbers::pi_v<float> / 4.0F;
  const Affine turned{.a = std::cos(turn),
                      .b = std::sin(turn),
                      .c = -std::sin(turn),
                      .d = std::cos(turn),
                      .e = 60.0F,
                      .f = 0.0F};
  const Rect rect{20.0F, 10.0F, 40.0F, 20.0F};
  auto builder = MakeBuilder();
  DrawList list;
  list.PushMotion(turned, 1.0F);
  GlassCommand surface = GlassAt(rect, 1.0F);
  surface.fallback = Rgba{0, 1, 0, 1};
  list.DrawGlass(surface);
  list.PopMotion();
  builder->SetDrawList(list);
  const auto frame = builder->BuildOverlay(Target());
  ASSERT_TRUE(frame.ok());
  ASSERT_EQ(frame->glass.size(), 1U);
  const penumbra::desktop::OverlayGlass& glass = frame->glass.front();
  const std::array<Point, 4> corners = {
      turned.Apply(Point{rect.x, rect.y}),
      turned.Apply(Point{rect.Right(), rect.y}),
      turned.Apply(Point{rect.x, rect.Bottom()}),
      turned.Apply(Point{rect.Right(), rect.Bottom()})};
  float left = corners[0].x;
  float top = corners[0].y;
  float right = left;
  float bottom = top;
  for (const Point& corner : corners) {
    left = std::min(left, corner.x);
    top = std::min(top, corner.y);
    right = std::max(right, corner.x);
    bottom = std::max(bottom, corner.y);
  }
  EXPECT_EQ(glass.box.x, std::lround(left));
  EXPECT_EQ(glass.box.y, std::lround(top));
  EXPECT_EQ(glass.box.x + glass.box.width, std::lround(right));
  EXPECT_EQ(glass.box.y + glass.box.height, std::lround(bottom));

  const auto backdrop = LayerOf(*frame, glass.backdrop);
  ASSERT_EQ(backdrop.size(), 6U);
  constexpr std::array<std::size_t, 6> kCornerOf = {0, 1, 2, 1, 3, 2};
  for (std::size_t index = 0; index < backdrop.size(); ++index) {
    SCOPED_TRACE(index);
    const penumbra::desktop::OverlayVertex& vertex = backdrop[index];
    const Point& corner = corners.at(kCornerOf.at(index));
    EXPECT_NEAR(vertex.x, corner.x, 1e-3F);
    EXPECT_NEAR(vertex.y, corner.y, 1e-3F);
    EXPECT_NEAR(vertex.u,
                (corner.x - static_cast<float>(glass.box.x)) /
                    static_cast<float>(glass.box.width),
                1e-4F);
    EXPECT_NEAR(vertex.v,
                (corner.y - static_cast<float>(glass.box.y)) /
                    static_cast<float>(glass.box.height),
                1e-4F);
  }
  EXPECT_LT(rect.width * rect.height,
            static_cast<float>(glass.box.width * glass.box.height));
  EXPECT_TRUE(penumbra::desktop::ValidateOverlayFrame(*frame, Target()).ok());
}

TEST_F(OverlayBuilderTest, TheGlassFallbackIsTheBoxThatASolidSurfaceFills) {
  const float turn = std::numbers::pi_v<float> / 6.0F;
  const Affine turned{.a = std::cos(turn),
                      .b = std::sin(turn),
                      .c = -std::sin(turn),
                      .d = std::cos(turn),
                      .e = 40.0F,
                      .f = 5.0F};
  const Rect rect{20.0F, 10.0F, 40.0F, 20.0F};
  const Rgba fallback{1.2F, -0.1F, 0.3F, 0.8F};
  constexpr float kChromeAlpha = 0.5F;
  constexpr float kMotionOpacity = 0.75F;

  auto glass_builder = MakeBuilder();
  DrawList glass_list;
  glass_list.PushMotion(turned, kMotionOpacity);
  GlassCommand surface = GlassAt(rect, kChromeAlpha);
  surface.fallback = fallback;
  glass_list.DrawGlass(surface);
  glass_list.PopMotion();
  glass_builder->SetDrawList(glass_list);
  const auto glass_frame = glass_builder->BuildOverlay(Target(2.0F));
  ASSERT_TRUE(glass_frame.ok());
  ASSERT_EQ(glass_frame->glass.size(), 1U);

  auto solid_builder = MakeBuilder();
  DrawList solid_list;
  solid_list.PushMotion(turned, kMotionOpacity);
  solid_list.FillRoundedRect(rect, 0, Scaled(fallback, kChromeAlpha));
  solid_list.PopMotion();
  solid_builder->SetDrawList(solid_list);
  const auto solid_frame = solid_builder->BuildOverlay(Target(2.0F));
  ASSERT_TRUE(solid_frame.ok());
  ASSERT_EQ(solid_frame->batches.size(), 1U);

  const auto layer = LayerOf(*glass_frame, glass_frame->glass.front().fallback);
  EXPECT_FLOAT_EQ(layer.front().red, 1.2F);
  EXPECT_FLOAT_EQ(layer.front().green, -0.1F);
  ExpectSameQuad(layer, solid_frame->vertices.subspan(
                            solid_frame->batches.front().first_vertex,
                            solid_frame->batches.front().vertex_count));
}

TEST_F(OverlayBuilderTest, KeepsGlassLayersOutOfTheBatchesAroundThem) {
  const Rgba white{1.0F, 1.0F, 1.0F, 1.0F};
  auto builder = MakeBuilder();
  DrawList list;
  list.FillRoundedRect(Rect{0.0F, 0.0F, 10.0F, 10.0F}, 0, white);
  GlassCommand surface = GlassAt(Rect{10.0F, 20.0F, 40.0F, 10.0F}, 1.0F);
  surface.tint = Rgba{1, 0, 0, 0.25F};
  surface.fallback = Rgba{0, 1, 0, 1};
  list.DrawGlass(surface);
  list.FillRoundedRect(Rect{50.0F, 50.0F, 10.0F, 10.0F}, 0, white);
  builder->SetDrawList(list);
  const auto frame = builder->BuildOverlay(Target());
  ASSERT_TRUE(frame.ok());
  ASSERT_EQ(frame->glass.size(), 1U);
  ASSERT_EQ(frame->batches.size(), 2U);
  const penumbra::desktop::OverlayGlass& glass = frame->glass.front();
  EXPECT_EQ(frame->batches[0].first_vertex, 0U);
  EXPECT_EQ(frame->batches[0].vertex_count, 6U);
  EXPECT_EQ(glass.backdrop.first_vertex, 6U);
  EXPECT_EQ(glass.tint.first_vertex, 12U);
  EXPECT_EQ(glass.fallback.first_vertex, 18U);
  EXPECT_EQ(frame->batches[1].first_vertex, 24U);
  EXPECT_EQ(frame->batches[1].vertex_count, 6U);
  EXPECT_TRUE(penumbra::desktop::ValidateOverlayFrame(*frame, Target()).ok());
}

TEST_F(OverlayBuilderTest, ClipsGlassLayersToTheClipTheyWereDrawnIn) {
  auto builder = MakeBuilder();
  DrawList list;
  list.PushClip(Rect{0.0F, 0.0F, 30.0F, 100.0F});
  GlassCommand surface = GlassAt(Rect{10.0F, 20.0F, 40.0F, 10.0F}, 1.0F);
  surface.fallback = Rgba{0, 1, 0, 1};
  list.DrawGlass(surface);
  list.DrawGlass(GlassAt(Rect{40.0F, 20.0F, 40.0F, 10.0F}, 1.0F));
  list.PopClip();
  builder->SetDrawList(list);
  const auto frame = builder->BuildOverlay(Target());
  ASSERT_TRUE(frame.ok());
  ASSERT_EQ(frame->glass.size(), 1U);
  EXPECT_EQ(frame->glass.front().box,
            (penumbra::desktop::PixelRect{10, 20, 40, 10}));
  EXPECT_EQ(frame->glass.front().scissor,
            (penumbra::desktop::PixelRect{0, 0, 30, 100}));
}

TEST_F(OverlayBuilderTest, SplitsBatchesAtClipsAndDropsEmptyOnes) {
  auto builder = MakeBuilder();
  const Rgba white{1.0F, 1.0F, 1.0F, 1.0F};
  const Rect box{10.0F, 10.0F, 30.0F, 30.0F};
  DrawList list;
  list.FillRoundedRect(box, 2.0F, white);
  list.PushClip(Rect{20.0F, 20.0F, 40.0F, 40.0F});
  list.FillRoundedRect(box, 2.0F, white);
  list.PopClip();
  list.PushClip(Rect{500.0F, 500.0F, 40.0F, 40.0F});
  list.FillRoundedRect(box, 2.0F, white);
  list.PopClip();
  builder->SetDrawList(list);
  const auto frame = builder->BuildOverlay(Target());
  ASSERT_TRUE(frame.ok());
  ASSERT_EQ(frame->batches.size(), 2U);
  EXPECT_EQ(frame->batches[1].scissor,
            (penumbra::desktop::PixelRect{20, 20, 40, 40}));
  EXPECT_EQ(frame->batches[1].first_vertex, 6U);
  EXPECT_EQ(frame->vertices.size(), 12U);
  EXPECT_TRUE(penumbra::desktop::ValidateOverlayFrame(*frame, Target()).ok());
}

TEST_F(OverlayBuilderTest, SendsBothAtlasesWholeOnTheFirstFrame) {
  auto builder = MakeBuilder(256);
  builder->SetDrawList(TextList('H', 16.0F));
  const auto frame = builder->BuildOverlay(Target());
  ASSERT_TRUE(frame.ok());
  ASSERT_EQ(frame->atlas_updates.size(), 2U);
  const auto* icons = Find(*frame, penumbra::desktop::OverlayAtlas::kIcons);
  const auto* glyphs = Find(*frame, penumbra::desktop::OverlayAtlas::kGlyphs);
  ASSERT_NE(icons, nullptr);
  ASSERT_NE(glyphs, nullptr);
  EXPECT_GT(icons->atlas_size.width, 0);
  EXPECT_GT(icons->atlas_size.height, 0);
  EXPECT_EQ(icons->region.width, icons->atlas_size.width);
  EXPECT_EQ(icons->region.height, icons->atlas_size.height);
  EXPECT_EQ(icons->coverage.size(),
            static_cast<std::size_t>(icons->atlas_size.width) *
                static_cast<std::size_t>(icons->atlas_size.height));
  EXPECT_EQ(glyphs->atlas_size.width, 256);
  EXPECT_EQ(glyphs->region.width, 256);
  EXPECT_EQ(glyphs->region.height, 256);
  EXPECT_EQ(glyphs->coverage.size(), 256U * 256U);
  EXPECT_TRUE(penumbra::desktop::ValidateOverlayFrame(*frame, Target()).ok());
}

TEST_F(OverlayBuilderTest, SendsOnlyTheDirtyRectangleAfterwards) {
  auto builder = MakeBuilder(256);
  builder->SetDrawList(TextList('H', 16.0F));
  ASSERT_TRUE(builder->BuildOverlay(Target()).ok());
  const auto unchanged = builder->BuildOverlay(Target());
  ASSERT_TRUE(unchanged.ok());
  EXPECT_TRUE(unchanged->atlas_updates.empty());
  builder->SetDrawList(TextList('W', 16.0F));
  const auto frame = builder->BuildOverlay(Target());
  ASSERT_TRUE(frame.ok());
  ASSERT_EQ(frame->atlas_updates.size(), 1U);
  const penumbra::desktop::OverlayAtlasUpdate& update =
      frame->atlas_updates.front();
  EXPECT_EQ(update.atlas, penumbra::desktop::OverlayAtlas::kGlyphs);
  EXPECT_LT(update.region.width, 256);
  EXPECT_GT(update.region.width, 0);
  EXPECT_GT(update.region.x, 0);
  EXPECT_EQ(
      update.coverage.size(),
      static_cast<std::size_t>(update.region.width) * update.region.height);
  EXPECT_TRUE(penumbra::desktop::ValidateOverlayFrame(*frame, Target()).ok());
  const auto repeated = builder->BuildOverlay(Target());
  ASSERT_TRUE(repeated.ok());
  EXPECT_TRUE(repeated->atlas_updates.empty());
}

TEST_F(OverlayBuilderTest, ResendsTheIconAtlasWhenTheDensityChanges) {
  auto builder = MakeBuilder(256);
  builder->SetDrawList(TextList('H', 16.0F));
  const auto first = builder->BuildOverlay(Target(1.0F));
  ASSERT_TRUE(first.ok());
  const auto* one = Find(*first, penumbra::desktop::OverlayAtlas::kIcons);
  ASSERT_NE(one, nullptr);
  const int one_width = one->atlas_size.width;
  const auto same = builder->BuildOverlay(Target(1.0F));
  ASSERT_TRUE(same.ok());
  EXPECT_EQ(Find(*same, penumbra::desktop::OverlayAtlas::kIcons), nullptr);
  const auto sharper = builder->BuildOverlay(Target(3.0F));
  ASSERT_TRUE(sharper.ok());
  const auto* three = Find(*sharper, penumbra::desktop::OverlayAtlas::kIcons);
  ASSERT_NE(three, nullptr);
  EXPECT_GT(three->atlas_size.width, one_width);
  EXPECT_EQ(three->region.width, three->atlas_size.width);
  EXPECT_EQ(three->region.height, three->atlas_size.height);
  EXPECT_TRUE(
      penumbra::desktop::ValidateOverlayFrame(*sharper, Target(3.0F)).ok());
}

TEST_F(OverlayBuilderTest, RedrawingOneIconSendsOnlyItsCell) {
  auto builder = MakeBuilder(256);
  builder->SetDrawList(TextList('H', 16.0F));
  ASSERT_TRUE(builder->BuildOverlay(Target()).ok());
  const absl::StatusOr<umbra::theme::SvgIcon> square =
      umbra::theme::ReadSvgIcon(
          "<svg viewBox=\"0 0 24 24\"><path d=\"M 0 0 L 24 0 L 24 24 L 0 24 "
          "Z\"/></svg>");
  ASSERT_TRUE(square.ok());
  ASSERT_TRUE(builder->RedrawIcon(IconId::kSeek, *square).ok());
  const auto frame = builder->BuildOverlay(Target());
  ASSERT_TRUE(frame.ok());
  const auto* update = Find(*frame, penumbra::desktop::OverlayAtlas::kIcons);
  ASSERT_NE(update, nullptr);
  EXPECT_LT(update->region.width, update->atlas_size.width);
  EXPECT_GT(update->region.width, 0);
  EXPECT_EQ(update->coverage.size(),
            static_cast<std::size_t>(update->region.width) *
                static_cast<std::size_t>(update->region.height));
  EXPECT_EQ(
      update->coverage[(static_cast<std::size_t>(update->region.height / 2) *
                        static_cast<std::size_t>(update->region.width)) +
                       static_cast<std::size_t>(update->region.width / 2)],
      255);
  EXPECT_TRUE(penumbra::desktop::ValidateOverlayFrame(*frame, Target()).ok());
  const auto repeated = builder->BuildOverlay(Target());
  ASSERT_TRUE(repeated.ok());
  EXPECT_EQ(Find(*repeated, penumbra::desktop::OverlayAtlas::kIcons), nullptr);
  const auto denser = builder->BuildOverlay(Target(2.0F));
  ASSERT_TRUE(denser.ok());
  const auto* rebuilt = Find(*denser, penumbra::desktop::OverlayAtlas::kIcons);
  ASSERT_NE(rebuilt, nullptr);
  EXPECT_EQ(rebuilt->region.width, rebuilt->atlas_size.width);
}

TEST_F(OverlayBuilderTest, ActivatingAThemeResendsTheWholeIconAtlas) {
  auto builder = MakeBuilder(256);
  builder->SetDrawList(TextList('H', 16.0F));
  ASSERT_TRUE(builder->BuildOverlay(Target()).ok());
  absl::StatusOr<std::shared_ptr<const IconSet>> defaults = DefaultIconSet();
  ASSERT_TRUE(defaults.ok());
  IconSet incomplete(**defaults);
  incomplete.erase("pause");
  EXPECT_FALSE(builder->SetIcons(incomplete).ok());
  const auto kept = builder->BuildOverlay(Target());
  ASSERT_TRUE(kept.ok());
  EXPECT_EQ(Find(*kept, penumbra::desktop::OverlayAtlas::kIcons), nullptr);
  ASSERT_TRUE(builder->SetIcons(IconSet(**defaults)).ok());
  const auto frame = builder->BuildOverlay(Target());
  ASSERT_TRUE(frame.ok());
  const auto* update = Find(*frame, penumbra::desktop::OverlayAtlas::kIcons);
  ASSERT_NE(update, nullptr);
  EXPECT_EQ(update->region.width, update->atlas_size.width);
  EXPECT_EQ(update->region.height, update->atlas_size.height);
}

TEST_F(OverlayBuilderTest, ResendsWhatADiscardedFrameCarried) {
  auto builder = MakeBuilder(256);
  const auto bitmap = std::make_shared<umbra::player::BitmapCue>();
  bitmap->width = 1;
  bitmap->height = 1;
  bitmap->rgba = {1, 2, 3, 255};
  DrawList list = TextList('H', 16.0F);
  list.DrawImage(Rect{0, 0, 10, 10}, bitmap);
  builder->SetDrawList(list);
  const auto rejected = builder->BuildOverlay(Target());
  ASSERT_TRUE(rejected.ok());
  ASSERT_EQ(rejected->image_updates.size(), 1U);
  const std::uint64_t id = rejected->image_updates.front().id;
  builder->DiscardOverlay();
  const auto retried = builder->BuildOverlay(Target());
  ASSERT_TRUE(retried.ok());
  EXPECT_EQ(retried->atlas_updates.size(), 2U);
  ASSERT_EQ(retried->image_updates.size(), 1U);
  EXPECT_EQ(retried->image_updates.front().id, id);
  builder->SetDrawList(DrawList());
  ASSERT_TRUE(builder->BuildOverlay(Target()).ok());
  builder->DiscardOverlay();
  const auto released = builder->BuildOverlay(Target());
  ASSERT_TRUE(released.ok());
  ASSERT_EQ(released->released_images.size(), 1U);
  EXPECT_EQ(released->released_images.front(), id);
  const auto settled = builder->BuildOverlay(Target());
  ASSERT_TRUE(settled.ok());
  EXPECT_TRUE(settled->released_images.empty());
}

TEST_F(OverlayBuilderTest, CopiesTheDirtyRegionRowByRow) {
  auto builder = MakeBuilder(256);
  builder->SetDrawList(TextList('H', 16.0F));
  ASSERT_TRUE(builder->BuildOverlay(Target()).ok());
  GlyphAtlas reference(256);
  const std::unique_ptr<FontFace> face = *FontFace::Create(EmbeddedFontData());
  ASSERT_TRUE(reference.Lookup(*face, GlyphOf('H'), 16.0F).ok());
  ASSERT_TRUE(reference.Lookup(*face, GlyphOf('W'), 16.0F).ok());
  builder->SetDrawList(TextList('W', 16.0F));
  const auto frame = builder->BuildOverlay(Target());
  ASSERT_TRUE(frame.ok());
  const penumbra::desktop::OverlayAtlasUpdate& update =
      frame->atlas_updates.front();
  for (int row = 0; row < update.region.height; ++row) {
    for (int column = 0; column < update.region.width; ++column) {
      const std::size_t source =
          (static_cast<std::size_t>(update.region.y + row) * 256) +
          static_cast<std::size_t>(update.region.x + column);
      const std::size_t packed =
          (static_cast<std::size_t>(row) * update.region.width) +
          static_cast<std::size_t>(column);
      ASSERT_EQ(update.coverage[packed], reference.Pixels().at(source));
    }
  }
}

TEST_F(OverlayBuilderTest, ResendsTheWholeGlyphAtlasAfterAReset) {
  auto builder = MakeBuilder(32);
  builder->SetDrawList(TextList('H', 20.0F));
  ASSERT_TRUE(builder->BuildOverlay(Target()).ok());
  ASSERT_EQ(builder->AtlasGlyphCount(), 1U);
  builder->SetDrawList(TextList('W', 28.0F));
  const auto frame = builder->BuildOverlay(Target());
  ASSERT_TRUE(frame.ok());
  EXPECT_EQ(builder->AtlasGlyphCount(), 1U);
  EXPECT_EQ(frame->vertices.size(), 6U);
  const auto* glyphs = Find(*frame, penumbra::desktop::OverlayAtlas::kGlyphs);
  ASSERT_NE(glyphs, nullptr);
  EXPECT_EQ(glyphs->region.x, 0);
  EXPECT_EQ(glyphs->region.y, 0);
  EXPECT_EQ(glyphs->region.width, 32);
  EXPECT_EQ(glyphs->region.height, 32);
  EXPECT_EQ(Find(*frame, penumbra::desktop::OverlayAtlas::kIcons), nullptr);
  EXPECT_TRUE(penumbra::desktop::ValidateOverlayFrame(*frame, Target()).ok());
}

TEST_F(OverlayBuilderTest, UploadsABitmapOnceAndPremultipliesItsAlpha) {
  auto builder = MakeBuilder();
  auto bitmap = std::make_shared<umbra::player::BitmapCue>();
  bitmap->width = 2;
  bitmap->height = 1;
  bitmap->rgba = {200, 100, 50, 128, 10, 20, 30, 0};
  DrawList list;
  list.DrawImage(Rect{10, 10, 40, 20}, bitmap, 0.5F);
  builder->SetDrawList(list);
  const auto first = builder->BuildOverlay(Target());
  ASSERT_TRUE(first.ok());
  ASSERT_EQ(first->image_updates.size(), 1U);
  const auto& update = first->image_updates.front();
  EXPECT_EQ(update.size.width, 2);
  EXPECT_EQ(update.size.height, 1);
  ASSERT_EQ(update.rgba.size(), 8U);
  EXPECT_EQ(update.rgba[0], 100);
  EXPECT_EQ(update.rgba[1], 50);
  EXPECT_EQ(update.rgba[2], 25);
  EXPECT_EQ(update.rgba[3], 128);
  EXPECT_EQ(update.rgba[4], 0);
  EXPECT_EQ(update.rgba[7], 0);
  ASSERT_EQ(first->batches.size(), 1U);
  EXPECT_EQ(first->batches[0].image, update.id);
  EXPECT_EQ(first->vertices.size(), 6U);
  EXPECT_FLOAT_EQ(first->vertices[0].kind, 3.0F);
  EXPECT_FLOAT_EQ(first->vertices[0].alpha, 0.5F);
  EXPECT_FLOAT_EQ(first->vertices[0].x, 10.0F);
  EXPECT_FLOAT_EQ(first->vertices[5].y, 30.0F);
  EXPECT_TRUE(penumbra::desktop::ValidateOverlayFrame(*first, Target()).ok());
  EXPECT_EQ(builder->ResidentImageCount(), 1U);
  const std::uint64_t id = update.id;
  const auto second = builder->BuildOverlay(Target());
  ASSERT_TRUE(second.ok());
  EXPECT_TRUE(second->image_updates.empty());
  EXPECT_TRUE(second->released_images.empty());
  ASSERT_EQ(second->batches.size(), 1U);
  EXPECT_EQ(second->batches[0].image, id);
  EXPECT_EQ(Find(*second, penumbra::desktop::OverlayAtlas::kGlyphs), nullptr);
}

TEST_F(OverlayBuilderTest, ReleasesABitmapWhenItLeavesTheDrawList) {
  auto builder = MakeBuilder();
  auto bitmap = std::make_shared<umbra::player::BitmapCue>();
  bitmap->width = 1;
  bitmap->height = 1;
  bitmap->rgba = {1, 2, 3, 255};
  DrawList list;
  list.DrawImage(Rect{0, 0, 10, 10}, bitmap);
  builder->SetDrawList(list);
  const auto shown = builder->BuildOverlay(Target());
  ASSERT_TRUE(shown.ok());
  const std::uint64_t id = shown->image_updates.front().id;
  builder->SetDrawList(DrawList());
  const auto hidden = builder->BuildOverlay(Target());
  ASSERT_TRUE(hidden.ok());
  ASSERT_EQ(hidden->released_images.size(), 1U);
  EXPECT_EQ(hidden->released_images.front(), id);
  EXPECT_TRUE(hidden->image_updates.empty());
  EXPECT_EQ(builder->ResidentImageCount(), 0U);
  builder->SetDrawList(list);
  const auto again = builder->BuildOverlay(Target());
  ASSERT_TRUE(again.ok());
  ASSERT_EQ(again->image_updates.size(), 1U);
  EXPECT_NE(again->image_updates.front().id, id);
}

TEST_F(OverlayBuilderTest, SplitsBatchesWhereTheBoundImageChanges) {
  auto builder = MakeBuilder();
  auto first = std::make_shared<umbra::player::BitmapCue>();
  first->width = 1;
  first->height = 1;
  first->rgba = {255, 255, 255, 255};
  auto second = std::make_shared<umbra::player::BitmapCue>(*first);
  DrawList list;
  list.FillRoundedRect(Rect{0, 0, 20, 20}, 0, Rgba{1, 0, 0, 1});
  list.DrawImage(Rect{0, 0, 10, 10}, first);
  list.DrawImage(Rect{20, 0, 10, 10}, first);
  list.DrawImage(Rect{40, 0, 10, 10}, second);
  list.FillRoundedRect(Rect{0, 40, 20, 20}, 0, Rgba{0, 1, 0, 1});
  builder->SetDrawList(std::move(list));
  const auto frame = builder->BuildOverlay(Target());
  ASSERT_TRUE(frame.ok());
  ASSERT_EQ(frame->batches.size(), 4U);
  EXPECT_EQ(frame->batches[0].image, 0U);
  EXPECT_NE(frame->batches[1].image, 0U);
  EXPECT_EQ(frame->batches[1].vertex_count, 12U);
  EXPECT_NE(frame->batches[2].image, 0U);
  EXPECT_NE(frame->batches[2].image, frame->batches[1].image);
  EXPECT_EQ(frame->batches[3].image, 0U);
  EXPECT_EQ(frame->image_updates.size(), 2U);
  EXPECT_TRUE(penumbra::desktop::ValidateOverlayFrame(*frame, Target()).ok());
}

TEST_F(OverlayBuilderTest, IgnoresBitmapsThatDoNotMatchTheirSize) {
  auto builder = MakeBuilder();
  auto broken = std::make_shared<umbra::player::BitmapCue>();
  broken->width = 4;
  broken->height = 4;
  broken->rgba.assign(8, 0);
  DrawList list;
  list.DrawImage(Rect{0, 0, 10, 10}, broken);
  list.DrawImage(Rect{0, 0, 10, 10}, nullptr);
  builder->SetDrawList(std::move(list));
  const auto frame = builder->BuildOverlay(Target());
  ASSERT_TRUE(frame.ok());
  EXPECT_TRUE(frame->vertices.empty());
  EXPECT_TRUE(frame->image_updates.empty());
  EXPECT_EQ(builder->ResidentImageCount(), 0U);
}

TEST_F(OverlayBuilderTest, CallsTheHookBeforeEachBuild) {
  auto builder = MakeBuilder();
  int calls = 0;
  penumbra::desktop::OverlayGamut seen = penumbra::desktop::OverlayGamut::kSrgb;
  builder->SetBeforeBuild(
      [&calls, &seen,
       &builder](const penumbra::desktop::OverlayTargetInfo& target) {
        ++calls;
        seen = target.gamut;
        builder->SetDrawList(TextList('H', 16.0F));
      });
  penumbra::desktop::OverlayTargetInfo wide = Target();
  wide.gamut = penumbra::desktop::OverlayGamut::kDisplayP3;
  const auto frame = builder->BuildOverlay(wide);
  ASSERT_TRUE(frame.ok());
  EXPECT_EQ(calls, 1);
  EXPECT_EQ(seen, penumbra::desktop::OverlayGamut::kDisplayP3);
  EXPECT_EQ(frame->vertices.size(), 6U);
  builder->SetBeforeBuild({});
}

}
}
