#include <SDL3/SDL_events.h>
#include <SDL3/SDL_keycode.h>
#include <SDL3/SDL_mouse.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/status.h"
#include "harness.h"
#include "lux/design_tokens/design_tokens.h"
#include "lux/desktop_ui/animation.h"
#include "lux/desktop_ui/caption_fonts.h"
#include "lux/desktop_ui/compose.h"
#include "lux/desktop_ui/draw_list.h"
#include "lux/desktop_ui/embedded_font.h"
#include "lux/desktop_ui/font_face.h"
#include "lux/desktop_ui/generated/icon_ids.h"
#include "lux/desktop_ui/geometry.h"
#include "lux/desktop_ui/glyph_atlas.h"
#include "lux/desktop_ui/icons.h"
#include "lux/desktop_ui/input_translator.h"
#include "lux/desktop_ui/layout.h"
#include "lux/desktop_ui/overlay_builder.h"
#include "lux/desktop_ui/strings.h"
#include "lux/desktop_ui/style.h"
#include "lux/desktop_ui/text_shaper.h"
#include "lux/desktop_ui/text_wrap.h"
#include "penumbra/desktop/video/overlay_frame.h"
#include "penumbra/desktop/video/video_geometry.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/shared_bytes.h"
#include "scenarios.h"
#include "umbra/observability/log.h"
#include "umbra/player/ass_parser.h"
#include "umbra/player/text_track.h"
#include "umbra/player/webvtt_parser.h"
#include "umbra/settings/platform.h"
#include "umbra/settings/settings_keys.h"
#include "umbra/settings/store.h"
#include "umbra/text/caption_preferences.h"
#include "umbra/ui/effect.h"
#include "umbra/ui/input.h"
#include "umbra/ui/keyboard_map.h"
#include "umbra/ui/player_menu.h"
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

TEST(IconTest, SignedDistanceFieldsAreInsideAtTheirCentres) {
  const IconSdfAtlas atlas;
  for (std::size_t index = 0; index < kIconCount; ++index) {
    const IconAtlasCell cell = IconSdfAtlas::Cell(static_cast<IconId>(index));
    const int size = IconSdfAtlas::Size();
    const int x =
        static_cast<int>((cell.u0 + cell.u1) / 2 * static_cast<float>(size));
    const int y =
        static_cast<int>((cell.v0 + cell.v1) / 2 * static_cast<float>(size));
    std::uint8_t maximum = 0;
    std::uint8_t minimum = 255;
    for (int row = -20; row <= 20; ++row) {
      for (int column = -20; column <= 20; ++column) {
        const std::uint8_t value =
            atlas.Pixels().at((static_cast<std::size_t>(y + row) *
                               static_cast<std::size_t>(size)) +
                              static_cast<std::size_t>(x + column));
        maximum = std::max(maximum, value);
        minimum = std::min(minimum, value);
      }
    }
    EXPECT_GT(maximum, 128) << index;
    EXPECT_LT(minimum, 128) << index;
  }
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
  const design_tokens::CubicBezier curve{
      .x1 = 0.2, .y1 = 0.0, .x2 = 0.0, .y2 = 1.0};
  EXPECT_NEAR(EvaluateEasing(curve, 0.0F), 0.0F, 1e-3);
  EXPECT_NEAR(EvaluateEasing(curve, 1.0F), 1.0F, 1e-3);
  float previous = 0;
  for (int step = 1; step <= 10; ++step) {
    const float value = EvaluateEasing(curve, static_cast<float>(step) / 10);
    EXPECT_GE(value, previous);
    previous = value;
  }
}

TEST(AnimationTest, ChromeFadeRunsForTheMotionDuration) {
  const design_tokens::Tokens tokens = design_tokens::Resolve();
  const Style style = StyleOf(tokens);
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

TEST(AnimationTest, ReducedMotionTurnsFadesAndSpinnersOff) {
  design_tokens::Context context;
  context.motion = design_tokens::Motion::kReduced;
  const Style style = StyleOf(design_tokens::Resolve(context));
  EXPECT_EQ(style.fade_us, 0);
  EXPECT_EQ(style.spinner_period_us, 0);
  ChromeFade fade;
  EXPECT_FLOAT_EQ(fade.Advance(true, 0, style), 1.0F);
  EXPECT_FLOAT_EQ(fade.Advance(false, 1, style), 0.0F);
  EXPECT_FLOAT_EQ(SpinnerPhase(123456, style.spinner_period_us), 0.0F);
}

class LayoutTest : public ::testing::Test {
 protected:
  Layout Compute(void (*scenario)(umbra::ui::Harness&), Size viewport,
                 const design_tokens::Context& context = {},
                 Locale locale = Locale::kEnglish) {
    harness_ = std::make_unique<umbra::ui::Harness>();
    scenario(*harness_);
    snapshot_ = harness_->Snapshot();
    tokens_ = design_tokens::Resolve(context);
    catalogue_ = StringCatalogue(locale);
    LayoutInput input;
    input.viewport = viewport;
    input.view_model = snapshot_.get();
    input.tokens = &tokens_;
    input.shaper = &Shaper();
    input.catalogue = &catalogue_;
    return ComputeLayout(input);
  }

  std::unique_ptr<umbra::ui::Harness> harness_;
  std::shared_ptr<const umbra::ui::ViewModel> snapshot_;
  design_tokens::Tokens tokens_;
  StringCatalogue catalogue_;
};

TEST_F(LayoutTest, EveryControlMeetsTheMinimumTargetAndStaysInside) {
  const Layout layout = Compute(testing::Playing, Size{480, 270});
  const auto target = static_cast<float>(tokens_.lux_token_target_sminimum);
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
  tokens_ = design_tokens::Resolve({});
  catalogue_ = StringCatalogue{};
  LayoutInput input;
  input.viewport = Size{480, 270};
  input.view_model = snapshot_.get();
  input.tokens = &tokens_;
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
  tokens_ = design_tokens::Resolve({});
  catalogue_ = StringCatalogue{};
  LayoutInput input;
  input.viewport = Size{1920, 1080};
  input.view_model = snapshot_.get();
  input.tokens = &tokens_;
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
  tokens_ = design_tokens::Resolve({});
  catalogue_ = StringCatalogue{};
  LayoutInput input;
  input.viewport = Size{480, 270};
  input.view_model = snapshot_.get();
  input.tokens = &tokens_;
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

TEST_F(LayoutTest, TheControlBarDoesNotMirrorInRightToLeft) {
  const Layout plain = Compute(testing::Playing, Size{480, 270});
  const Layout mirrored =
      Compute(testing::Playing, Size{480, 270}, {}, Locale::kPseudoMirrored);
  EXPECT_EQ(plain.Find(umbra::ui::ControlId::kPlayPause)->hit,
            mirrored.Find(umbra::ui::ControlId::kPlayPause)->hit);
}

TEST_F(LayoutTest, NarrowWindowsDropTheVolumeSliderThenTheClock) {
  const Layout wide = Compute(testing::Playing, Size{480, 270});
  EXPECT_NE(wide.Find(umbra::ui::ControlId::kVolume), nullptr);
  ASSERT_TRUE(wide.time_box.has_value());
  const Layout narrow = Compute(testing::Playing, Size{320, 200});
  EXPECT_EQ(narrow.Find(umbra::ui::ControlId::kVolume), nullptr);
  EXPECT_NE(narrow.Find(umbra::ui::ControlId::kPlayPause), nullptr);
  for (const ControlLayout& control : narrow.controls) {
    EXPECT_LE(control.hit.Right(), 320.0F);
  }
}

TEST_F(LayoutTest, TokenModesChangeTheMetricsWithoutRendererChanges) {
  design_tokens::Context tv;
  tv.density = design_tokens::Density::kTv;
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
               std::int64_t now_us = 0) {
    const Layout layout = Compute(scenario, Size{480, 270});
    layout_ = layout;
    FrameInput input;
    input.view_model = snapshot_.get();
    input.layout = &layout_;
    input.tokens = &tokens_;
    input.shaper = &Shaper();
    input.catalogue = &catalogue_;
    input.now_us = now_us;
    input.chrome_alpha = chrome_alpha;
    return Compose(input);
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
    input.tokens = &tokens_;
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

  Layout layout_;
};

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
  const Style style = StyleOf(tokens_);
  const float step = style.font_caption + (2 * style.small);
  EXPECT_NEAR(boxes[0].x, kWidth * 0.8F, kTolerance);
  EXPECT_NEAR(boxes[1].Centre().x, kWidth * 0.1F, kTolerance);
  EXPECT_NEAR(boxes[2].Right(), kWidth * 0.2F, kTolerance);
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
  const Style style = StyleOf(tokens_);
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
  const Style style = StyleOf(tokens_);
  const float step = style.font_caption + (2 * style.small);
  constexpr float kTolerance = 1.0F;
  EXPECT_NEAR(boxes[0].y, 2 * step, kTolerance);
  EXPECT_NEAR(boxes[1].y, 3 * step, kTolerance);
  EXPECT_NEAR(boxes[2].y, 2 * step, kTolerance);
  EXPECT_NEAR(boxes[2].x, 48.0F, kTolerance);
  EXPECT_LT(boxes[2].Right(), boxes[0].x);
  EXPECT_NEAR(boxes[3].y, 270.0F - step, kTolerance);
  EXPECT_NEAR(boxes[4].y, 270.0F - (2 * step), kTolerance);
}

TEST_F(ComposeTest, SnapsTheFirstLineOfMultilineWebVttCues) {
  const auto webvtt = umbra::player::WebVttParser::Parse(
      "WEBVTT\n\n"
      "00:00.000 --> 00:02.000 line:-3 position:10%,line-left\nA\nB\n\n"
      "00:00.100 --> 00:02.000 line:-1 position:90%,line-right\nC\nD\n");
  ASSERT_EQ(webvtt.cues.size(), 2U);
  const auto boxes = CaptionBoxes(Captions(webvtt.cues, 1000000));
  ASSERT_EQ(boxes.size(), 2U);
  const Style style = StyleOf(tokens_);
  const float step = style.font_caption + (2 * style.small);
  constexpr float kTolerance = 1.0F;
  EXPECT_NEAR(boxes[0].y, 270.0F - (3 * step), kTolerance);
  EXPECT_NEAR(boxes[1].y, 270.0F - (2 * step), kTolerance);
  EXPECT_LE(boxes[1].Bottom(), 270.0F);
}

TEST_F(ComposeTest, ShowsAnOverflowingWebVttCueOnceARowOpens) {
  const auto webvtt = umbra::player::WebVttParser::Parse(
      "WEBVTT\n\n"
      "00:00.000 --> 00:01.000 line:-1\nA\n\n"
      "00:00.100 --> 00:02.000 line:-1\nB\n\n"
      "00:00.200 --> 00:02.000 line:-1\nC\n");
  ASSERT_EQ(webvtt.cues.size(), 3U);
  const Style style = StyleOf(design_tokens::Resolve({}));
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
  const Style style = StyleOf(tokens_);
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
      "00:00.000 --> 00:02.000 align:end line:0\nE\n");
  ASSERT_EQ(webvtt.cues.size(), 2U);
  const auto boxes = CaptionBoxes(Captions(webvtt.cues, 1000000));
  ASSERT_EQ(boxes.size(), 2U);
  EXPECT_FLOAT_EQ(boxes[0].x, 0.0F);
  EXPECT_FLOAT_EQ(boxes[1].Right(), 480.0F);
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

TEST_F(ComposeTest, KeepsLineBreaksAsSeparateCaptionLines) {
  const auto webvtt = umbra::player::WebVttParser::Parse(
      "WEBVTT\n\n00:00.000 --> 00:02.000\nFirst\nSecond line\n");
  ASSERT_EQ(webvtt.cues.size(), 1U);
  const DrawList list = Captions(webvtt.cues, 1000000);
  const auto boxes = CaptionBoxes(list);
  ASSERT_EQ(boxes.size(), 1U);
  const Style style = StyleOf(tokens_);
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
  const Style style = StyleOf(tokens_);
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
  const Style style = StyleOf(tokens_);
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
  const Style style = StyleOf(design_tokens::Resolve({}));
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
  const Style style = StyleOf(tokens_);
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
  const Style style = StyleOf(tokens_);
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
  const Style style = StyleOf(tokens_);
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
  const Rgba ring = FromToken(tokens_.lux_token_player_sfocus_sring);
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
  const auto target = static_cast<float>(tokens_.lux_token_target_sminimum);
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
  tokens_ = design_tokens::Resolve({});
  catalogue_ = StringCatalogue{};
  LayoutInput input;
  input.viewport = Size{480, 480};
  input.view_model = snapshot_.get();
  input.tokens = &tokens_;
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
  const Style style = StyleOf(tokens_);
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
  const Style style = StyleOf(tokens_);
  FrameInput input;
  input.view_model = snapshot_.get();
  input.layout = &layout_;
  input.tokens = &tokens_;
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
  const Style style = StyleOf(tokens_);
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
  EXPECT_EQ(icons->atlas_size.width, IconSdfAtlas::Size());
  EXPECT_EQ(icons->region.width, IconSdfAtlas::Size());
  EXPECT_EQ(
      icons->coverage.size(),
      static_cast<std::size_t>(IconSdfAtlas::Size()) * IconSdfAtlas::Size());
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

TEST_F(OverlayBuilderTest, CallsTheHookBeforeEachBuild) {
  auto builder = MakeBuilder();
  int calls = 0;
  builder->SetBeforeBuild([&calls, &builder] {
    ++calls;
    builder->SetDrawList(TextList('H', 16.0F));
  });
  const auto frame = builder->BuildOverlay(Target());
  ASSERT_TRUE(frame.ok());
  EXPECT_EQ(calls, 1);
  EXPECT_EQ(frame->vertices.size(), 6U);
  builder->SetBeforeBuild({});
}

}
}
