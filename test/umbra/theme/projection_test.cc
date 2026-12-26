#include "umbra/theme/projection.h"

#include <cstddef>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/escaping.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "gtest/gtest.h"
#include "manifest_test_support.h"
#include "theme_test_support.h"
#include "umbra/base/json.h"
#include "umbra/theme/bundle.h"
#include "umbra/theme/colour.h"
#include "umbra/theme/contract.h"
#include "umbra/theme/feed.h"
#include "umbra/theme/font_sanitiser.h"
#include "umbra/theme/layout.h"
#include "umbra/theme/resolver.h"
#include "umbra/theme/runtime_loader.h"
#include "umbra/theme/theme_files.h"
#include "umbra/theme/theme_fonts.h"

namespace umbra::theme {
namespace {

using manifest_testing::FilesFor;
using manifest_testing::ReadText;
using testing_support::Describe;

using Json = base::JsonValue;

std::map<std::string, std::string> PassingColours() {
  const auto quote = [](const char* hex) {
    return std::string("\"") + hex + "\"";
  };
  return {
      {"color.surface.base", quote("#101010")},
      {"color.surface.elevated", quote("#1c1c1c")},
      {"color.text.primary", quote("#ffffff")},
      {"color.text.secondary", quote("#d0d0d0")},
      {"color.control.background", quote("#202020")},
      {"color.control.foreground", quote("#ffffff")},
      {"color.control.hover", quote("#303030")},
      {"color.control.pressed", quote("#101010")},
      {"color.control.disabled", quote("#404040")},
      {"color.text.disabled", quote("#808080")},
      {"color.focus.ring", quote("#80c0ff")},
      {"color.accent.played",
       R"({"colorSpace":"display-p3","components":[0.2,0.8,0.4]})"},
      {"elevation.panel",
       R"([{"color":{"colorSpace":"srgb","components":[0,0,0],"alpha":0.5},)"
       R"("offsetX":{"value":0,"unit":"px"},"offsetY":{"value":2,"unit":"px"},)"
       R"("blur":{"value":0.25,"unit":"rem"},"spread":{"value":0,"unit":"px"},)"
       R"("inset":true},)"
       R"({"color":"{color.text.primary}",)"
       R"("offsetX":{"value":0,"unit":"px"},"offsetY":{"value":1,"unit":"px"},)"
       R"("blur":{"value":1,"unit":"px"},"spread":{"value":0,"unit":"px"}}])"}};
}

Json Parsed(const std::string& text) {
  absl::StatusOr<Json> parsed = base::ParseJson(text, base::JsonLimits{});
  EXPECT_TRUE(parsed.ok()) << text;
  return parsed.ok() ? *std::move(parsed) : Json{};
}

std::string StringOf(const Json* value) {
  const auto* text =
      value == nullptr ? nullptr : std::get_if<std::string>(&value->value);
  EXPECT_NE(text, nullptr);
  return text == nullptr ? std::string() : *text;
}

double NumberOf(const Json* value) {
  const auto* number =
      value == nullptr ? nullptr : std::get_if<base::JsonNumber>(&value->value);
  EXPECT_NE(number, nullptr);
  return number == nullptr ? 0 : number->AsDouble().value_or(0);
}

const Json::Array& ArrayOf(const Json* value) {
  static const Json::Array kNone;
  const auto* array =
      value == nullptr ? nullptr : std::get_if<Json::Array>(&value->value);
  EXPECT_NE(array, nullptr);
  return array == nullptr ? kNone : *array;
}

constexpr std::string_view kLighterSchemeTokens =
    R"({"color":{"surface":{"elevated":{"$type":"color","$value":"#2a2a2a"}},)"
    R"("text":{"secondary":{"$type":"color","$value":"#e6e6e6"}}}})";

std::vector<std::string> KeysOf(const Json* object) {
  std::vector<std::string> keys;
  const auto* members =
      object == nullptr ? nullptr : std::get_if<Json::Object>(&object->value);
  if (members != nullptr) {
    for (const base::JsonMember& member : *members) {
      keys.push_back(member.key);
    }
  }
  return keys;
}

class ProjectionTest : public testing::Test {
 protected:
  void SetUp() override {
    contract_ = EmbeddedContract();
    manifest_ =
        ReadText(std::string(LUX_THEME_FIXTURES) + "/harbour.theme.json");
  }

  [[nodiscard]] ThemeFiles Files() const {
    return FilesFor(manifest_, contract_, PassingColours());
  }

  void Set(const std::string& pointer, const std::string& json) {
    base::JsonValue manifest = manifest_testing::Parse(manifest_);
    manifest_testing::Edit(manifest, "set", pointer,
                           manifest_testing::Parse(json));
    manifest_ = manifest_testing::Serialise(manifest);
  }

  std::string Refused() {
    std::vector<Diagnostic> diagnostics;
    EXPECT_EQ(ThemeResolver::Create(Files(), contract_, diagnostics), nullptr);
    return Describe(diagnostics);
  }

  Json Section(const Selection& selection, ThemeSection section) {
    const std::shared_ptr<const ResolvedTheme> theme = Resolve(selection);
    return Parsed(ProjectSection(*theme, section));
  }

  std::unique_ptr<ThemeResolver> Create() {
    std::vector<Diagnostic> diagnostics;
    std::unique_ptr<ThemeResolver> resolver =
        ThemeResolver::Create(Files(), contract_, diagnostics);
    EXPECT_NE(resolver, nullptr) << Describe(diagnostics);
    return resolver;
  }

  std::shared_ptr<const ResolvedTheme> Resolve(const Selection& selection) {
    const std::unique_ptr<ThemeResolver> resolver = Create();
    EXPECT_NE(resolver, nullptr);
    std::vector<Diagnostic> diagnostics;
    std::shared_ptr<const ResolvedTheme> theme =
        resolver->Resolve(selection, diagnostics);
    EXPECT_NE(theme, nullptr) << Describe(diagnostics);
    return theme;
  }

  Json Tokens(const Selection& selection) {
    const std::shared_ptr<const ResolvedTheme> theme = Resolve(selection);
    return Parsed(ProjectSection(*theme, ThemeSection::kTokens));
  }

  Contract contract_;
  std::string manifest_;
};

TEST_F(ProjectionTest, NamesEverySectionAndPalette) {
  EXPECT_EQ(ThemeSectionName(ThemeSection::kPalette), "theme_palette");
  EXPECT_EQ(ThemeSectionName(ThemeSection::kTokens), "theme_tokens");
  EXPECT_EQ(ThemeSectionName(ThemeSection::kIcons), "theme_icons");
  EXPECT_EQ(ThemeSectionName(ThemeSection::kAnimations), "theme_animations");
  EXPECT_EQ(ThemeSectionName(ThemeSection::kSurfaces), "theme_surfaces");
  EXPECT_EQ(ThemeSectionName(ThemeSection::kFonts), "theme_fonts");
  EXPECT_EQ(PaletteIdentifier(Palette::kSrgb), "srgb");
  EXPECT_EQ(PaletteIdentifier(Palette::kDisplayP3), "display-p3");
  EXPECT_EQ(PaletteIdentifier(Palette::kRec2020), "rec2020");
  EXPECT_EQ(kThemeSections.size(), kThemeSectionCount);
}

TEST_F(ProjectionTest, WrapsABodyBehindItsVersionAndSchema) {
  EXPECT_EQ(WrapSection(7, "{}"), R"({"version":7,"schema":1})");
  EXPECT_EQ(WrapSection(12, R"({"a":1})"),
            R"({"version":12,"schema":1,"a":1})");
}

TEST_F(ProjectionTest, ProjectsTheSameThemeToTheSameBytes) {
  const std::shared_ptr<const ResolvedTheme> first = Resolve(Selection{});
  const std::shared_ptr<const ResolvedTheme> second = Resolve(Selection{});
  EXPECT_EQ(ProjectTheme(*first), ProjectTheme(*second));
  for (const std::string& body : ProjectTheme(*first)) {
    EXPECT_EQ(body.find('\n'), std::string::npos);
    EXPECT_EQ(body.front(), '{');
    EXPECT_EQ(body.back(), '}');
  }
}

TEST_F(ProjectionTest, EmitsResolvedColoursOfTheSelectedPaletteOnly) {
  const Selection srgb;
  Selection wide;
  wide.palette = Palette::kDisplayP3;
  const Json narrow_tokens = Tokens(srgb);
  const Json wide_tokens = Tokens(wide);
  const Json* narrow =
      narrow_tokens.Find("tokens")->Find("color.accent.played");
  const Json* wider = wide_tokens.Find("tokens")->Find("color.accent.played");
  EXPECT_EQ(StringOf(narrow->Find("type")), "color");
  EXPECT_EQ(StringOf(narrow->Find("value")->Find("space")), "srgb");
  EXPECT_NEAR(NumberOf(narrow->Find("value")->Find("green")), 0.80323, 1.5e-5);
  EXPECT_EQ(StringOf(wider->Find("value")->Find("space")), "display-p3");
  EXPECT_EQ(NumberOf(wider->Find("value")->Find("red")), 0.2);
  EXPECT_EQ(NumberOf(wider->Find("value")->Find("green")), 0.8);
  EXPECT_EQ(NumberOf(wider->Find("value")->Find("blue")), 0.4);
  EXPECT_EQ(NumberOf(wider->Find("value")->Find("alpha")), 1);
  EXPECT_EQ(StringOf(wide_tokens.Find("palette")), "display-p3");
}

TEST_F(ProjectionTest, TheTokenSectionNeverCarriesAuthoredColourSyntax) {
  for (const Palette palette : kPalettes) {
    Selection selection;
    selection.palette = palette;
    const std::string text =
        ProjectSection(*Resolve(selection), ThemeSection::kTokens);
    EXPECT_FALSE(absl::StrContains(text, "colorSpace"));
    EXPECT_FALSE(absl::StrContains(text, "components"));
    EXPECT_FALSE(absl::StrContains(text, "oklch"));
    EXPECT_FALSE(absl::StrContains(text, "{color."));
  }
}

TEST_F(ProjectionTest, ProjectsEveryTokenTypeToItsPlainForm) {
  Selection selection;
  selection.palette = Palette::kRec2020;
  selection.token_overrides["radius.medium"] = R"({"value":0.5,"unit":"rem"})";
  selection.token_overrides["motion.duration.short"] =
      R"({"value":0.25,"unit":"s"})";
  selection.token_overrides["typography.font_family.ui"] =
      R"(["inherit","system"])";
  const Json document = Tokens(selection);
  const Json* tokens = document.Find("tokens");
  EXPECT_EQ(NumberOf(tokens->Find("radius.medium")->Find("value")), 8);
  EXPECT_EQ(StringOf(tokens->Find("radius.medium")->Find("type")), "dimension");
  EXPECT_EQ(NumberOf(tokens->Find("motion.duration.short")->Find("value")),
            250);
  EXPECT_EQ(StringOf(tokens->Find("motion.duration.short")->Find("type")),
            "duration");
  const Json::Array& family =
      ArrayOf(tokens->Find("typography.font_family.ui")->Find("value"));
  ASSERT_EQ(family.size(), 2U);
  EXPECT_EQ(StringOf(&family.at(0)), "inherit");
  EXPECT_EQ(StringOf(&family.at(1)), "system");
  const Json::Array& bezier =
      ArrayOf(tokens->Find("motion.easing.standard")->Find("value"));
  EXPECT_EQ(bezier.size(), 4U);
  EXPECT_EQ(
      NumberOf(tokens->Find("typography.font_weight.bold")->Find("value")),
      400);
  EXPECT_EQ(StringOf(tokens->Find("opacity.disabled")->Find("type")), "number");
}

TEST_F(ProjectionTest, ANumberTooLargeToRoundIsPublishedUnchanged) {
  Selection selection;
  selection.token_overrides["layer.controls"] = "1e300";
  const Json document = Tokens(selection);
  EXPECT_EQ(
      NumberOf(document.Find("tokens")->Find("layer.controls")->Find("value")),
      1e300);
}

TEST_F(ProjectionTest, ShadowLayersCarryTheirMappedColoursAndPixelDimensions) {
  Selection selection;
  selection.palette = Palette::kDisplayP3;
  const Json document = Tokens(selection);
  const Json* shadow = document.Find("tokens")->Find("elevation.panel");
  EXPECT_EQ(StringOf(shadow->Find("type")), "shadow");
  const Json::Array& layers = ArrayOf(shadow->Find("value"));
  ASSERT_EQ(layers.size(), 2U);
  EXPECT_EQ(StringOf(layers[0].Find("color")->Find("space")), "display-p3");
  EXPECT_EQ(NumberOf(layers[0].Find("color")->Find("alpha")), 0.5);
  EXPECT_EQ(NumberOf(layers[0].Find("blur")), 4);
  EXPECT_EQ(NumberOf(layers[0].Find("offsetY")), 2);
  EXPECT_EQ(std::get<bool>(layers[0].Find("inset")->value), true);
  EXPECT_EQ(NumberOf(layers[1].Find("color")->Find("red")), 1);
  EXPECT_EQ(std::get<bool>(layers[1].Find("inset")->value), false);
}

TEST_F(ProjectionTest, ThePaletteSectionNamesTheThemeContextsAndOptions) {
  Selection selection;
  selection.contexts.scheme = "light";
  selection.contexts.high_contrast = true;
  selection.contexts.density = "tv";
  selection.contexts.reduced_motion = true;
  selection.palette = Palette::kRec2020;
  const Json palette =
      Parsed(ProjectSection(*Resolve(selection), ThemeSection::kPalette));
  EXPECT_EQ(StringOf(palette.Find("palette")), "rec2020");
  EXPECT_EQ(StringOf(palette.Find("theme")), "cat.lux.theme.harbour");
  const Json* contexts = palette.Find("contexts");
  EXPECT_EQ(StringOf(contexts->Find("scheme")), "light");
  EXPECT_EQ(StringOf(contexts->Find("contrast")), "high");
  EXPECT_EQ(StringOf(contexts->Find("density")), "tv");
  EXPECT_EQ(StringOf(contexts->Find("motion")), "reduced");
  EXPECT_EQ(StringOf(contexts->Find("dynamic_range")), "sdr");
  EXPECT_NE(palette.Find("options"), nullptr);
}

TEST_F(ProjectionTest, TheIconSectionHoldsEveryReplaceableIconAsPaths) {
  const std::shared_ptr<const ResolvedTheme> theme = Resolve(Selection{});
  ASSERT_NE(theme->icons, nullptr);
  EXPECT_EQ(theme->icons->size(), contract_.replaceable_icons.size());
  const Json document = Parsed(ProjectSection(*theme, ThemeSection::kIcons));
  const Json* icons = document.Find("icons");
  ASSERT_NE(icons, nullptr);
  for (const std::string& name : contract_.replaceable_icons) {
    const Json* icon = icons->Find(name);
    ASSERT_NE(icon, nullptr) << name;
    EXPECT_EQ(ArrayOf(icon->Find("view_box")).size(), 4U) << name;
    EXPECT_FALSE(ArrayOf(icon->Find("nodes")).empty()) << name;
  }
}

TEST_F(ProjectionTest, IconCommandsUseAbsoluteMoveLineCubicAndClose) {
  ThemeFiles files = Files();
  ASSERT_TRUE(files.contains("icons/play.svg")) << "fixture icon";
  files["icons/play.svg"] =
      R"(<svg viewBox="0 0 24 24"><path id="shape" fill="currentColor" )"
      R"(d="M2 2L10 2C12 2 14 4 14 6Z"/><circle cx="12" cy="12" r="3"/></svg>)";
  std::vector<Diagnostic> diagnostics;
  std::unique_ptr<ThemeResolver> resolver =
      ThemeResolver::Create(std::move(files), contract_, diagnostics);
  ASSERT_NE(resolver, nullptr) << Describe(diagnostics);
  const std::shared_ptr<const ResolvedTheme> theme =
      resolver->Resolve(Selection{}, diagnostics);
  ASSERT_NE(theme, nullptr);
  const Json document = Parsed(ProjectSection(*theme, ThemeSection::kIcons));
  const Json* play = document.Find("icons")->Find("play");
  const Json::Array& nodes = ArrayOf(play->Find("nodes"));
  const Json* path = nullptr;
  const Json* circle = nullptr;
  for (const Json& node : nodes) {
    const std::string element = StringOf(node.Find("element"));
    if (element == "path") {
      path = &node;
    } else if (element == "circle") {
      circle = &node;
    }
  }
  ASSERT_NE(path, nullptr);
  ASSERT_NE(circle, nullptr);
  const Json::Array& commands = ArrayOf(path->Find("commands"));
  ASSERT_EQ(commands.size(), 4U);
  EXPECT_EQ(ArrayOf(&commands.at(0)).size(), 3U);
  EXPECT_EQ(StringOf(&ArrayOf(&commands.at(0)).at(0)), "M");
  EXPECT_EQ(StringOf(&ArrayOf(&commands.at(1)).at(0)), "L");
  EXPECT_EQ(NumberOf(&ArrayOf(&commands.at(1)).at(1)), 10);
  EXPECT_EQ(StringOf(&ArrayOf(&commands.at(2)).at(0)), "C");
  EXPECT_EQ(ArrayOf(&commands.at(2)).size(), 7U);
  EXPECT_EQ(ArrayOf(&commands.at(3)).size(), 1U);
  EXPECT_EQ(StringOf(&ArrayOf(&commands.at(3)).at(0)), "Z");
  EXPECT_EQ(path->Find("attributes")->Find("d"), nullptr);
  EXPECT_EQ(StringOf(path->Find("attributes")->Find("fill")), "currentColor");
  EXPECT_EQ(StringOf(path->Find("attributes")->Find("id")), "shape");
  EXPECT_EQ(circle->Find("attributes")->Find("cx"), nullptr);
  EXPECT_EQ(circle->Find("attributes")->Find("r"), nullptr);
  EXPECT_FALSE(ArrayOf(circle->Find("commands")).empty());
  EXPECT_NE(path->Find("parent"), nullptr);
}

TEST_F(ProjectionTest, TheAnimationSectionHoldsEverySlotWithItsTiming) {
  const std::shared_ptr<const ResolvedTheme> theme = Resolve(Selection{});
  const Json document =
      Parsed(ProjectSection(*theme, ThemeSection::kAnimations));
  EXPECT_EQ(StringOf(document.Find("palette")), "srgb");
  const Json* animations = document.Find("animations");
  ASSERT_NE(animations, nullptr);
  ASSERT_FALSE(theme->animations.empty());
  for (const auto& [slot, animation] : theme->animations) {
    const Json* projected = animations->Find(slot);
    ASSERT_NE(projected, nullptr) << slot;
    EXPECT_EQ(NumberOf(projected->Find("duration_ms")),
              static_cast<double>(animation.duration_ms));
    EXPECT_EQ(ArrayOf(projected->Find("tracks")).size(),
              animation.tracks.size());
  }
  const Json* show = animations->Find("controls.show");
  EXPECT_EQ(std::get<bool>(show->Find("loop")->value), false);
  EXPECT_EQ(std::get<bool>(show->Find("alternate")->value), false);
  EXPECT_EQ(NumberOf(show->Find("delay_ms")), 0);
  const Json::Array& tracks = ArrayOf(show->Find("tracks"));
  const Json& fade = tracks.at(0);
  EXPECT_EQ(StringOf(fade.Find("target")), "region.bottom");
  EXPECT_EQ(StringOf(fade.Find("property")), "opacity");
  EXPECT_EQ(NumberOf(&ArrayOf(fade.Find("origin")).at(0)), 0.5);
  EXPECT_EQ(NumberOf(fade.Find("stop")), 0);
  const Json::Array& frames = ArrayOf(fade.Find("keyframes"));
  ASSERT_EQ(frames.size(), 2U);
  EXPECT_EQ(NumberOf(frames.at(0).Find("offset")), 0);
  EXPECT_EQ(NumberOf(frames.at(0).Find("value")), 0);
  EXPECT_EQ(NumberOf(frames.at(1).Find("value")), 1);
  const Json& pop = tracks.at(1);
  EXPECT_EQ(NumberOf(pop.Find("stagger_ms")), 24);
  const Json& first = ArrayOf(pop.Find("keyframes")).at(0);
  EXPECT_EQ(ArrayOf(first.Find("value")).size(), 2U);
  EXPECT_EQ(StringOf(first.Find("easing")->Find("kind")), "samples");
  EXPECT_FALSE(ArrayOf(first.Find("easing")->Find("samples")).empty());
}

TEST_F(ProjectionTest, AnimationKeyframesNameMorphSourcesAndCurves) {
  const Json document = Section(Selection{}, ThemeSection::kAnimations);
  const Json* animations = document.Find("animations");
  const Json& morph =
      ArrayOf(animations->Find("fullscreenToggle")->Find("tracks")).at(0);
  const Json::Array& frames = ArrayOf(morph.Find("keyframes"));
  EXPECT_EQ(StringOf(frames.at(0).Find("value")), "fullscreen_enter");
  EXPECT_EQ(StringOf(frames.at(1).Find("value")), "fullscreen_exit");
  EXPECT_EQ(StringOf(frames.at(0).Find("easing")->Find("kind")), "curve");
  EXPECT_EQ(ArrayOf(frames.at(0).Find("easing")->Find("curve")).size(), 4U);
  EXPECT_EQ(StringOf(frames.at(1).Find("easing")->Find("kind")), "linear");
}

TEST_F(ProjectionTest, AnimationColoursAreInTheSelectedPalette) {
  for (const Palette palette : kPalettes) {
    Selection selection;
    selection.palette = palette;
    const Json document = Section(selection, ThemeSection::kAnimations);
    size_t colours = 0;
    for (const Json& track :
         ArrayOf(document.Find("animations")->Find("error")->Find("tracks"))) {
      if (StringOf(track.Find("property")) != "stroke") {
        continue;
      }
      for (const Json& frame : ArrayOf(track.Find("keyframes"))) {
        ++colours;
        EXPECT_EQ(StringOf(frame.Find("value")->Find("space")),
                  PaletteIdentifier(palette));
      }
    }
    EXPECT_GT(colours, 1U);
  }
}

TEST_F(ProjectionTest, TheSlotListsAreTheSameInBothMotionContexts) {
  Selection reduced;
  reduced.contexts.reduced_motion = true;
  const Json full = Section(Selection{}, ThemeSection::kAnimations);
  const Json calm = Section(reduced, ThemeSection::kAnimations);
  for (const Json* document : {&full, &calm}) {
    std::vector<std::string> slots;
    for (const Json& slot : ArrayOf(document->Find("slots"))) {
      slots.push_back(StringOf(&slot));
    }
    std::vector<std::string> expected;
    for (const auto& [slot, animation] : Resolve(Selection{})->animations) {
      expected.push_back(slot);
    }
    EXPECT_EQ(slots, expected);
    std::vector<std::string> variants;
    for (const Json& slot : ArrayOf(document->Find("reduced_slots"))) {
      variants.push_back(StringOf(&slot));
    }
    std::vector<std::string> reduced_expected;
    for (const auto& [slot, animation] : Resolve(reduced)->animations) {
      reduced_expected.push_back(slot);
    }
    EXPECT_EQ(variants, reduced_expected);
  }
}

TEST_F(ProjectionTest, ReducedMotionPublishesOnlyTheReducedForms) {
  Selection selection;
  selection.contexts.reduced_motion = true;
  const Json document = Section(selection, ThemeSection::kAnimations);
  const Json* animations = document.Find("animations");
  const Json* show = animations->Find("controls.show");
  ASSERT_NE(show, nullptr);
  EXPECT_EQ(NumberOf(show->Find("duration_ms")), 120);
  EXPECT_EQ(animations->Find("captionsToggle"), nullptr);
}

TEST_F(ProjectionTest, TheSurfaceSectionResolvesEveryKindOfSurface) {
  Set("/surfaces/band", R"({"kind":"scrim","color":)"
                        R"({"colorSpace":"display-p3",)"
                        R"("components":[0.2,0.8,0.4],"alpha":0.5}})");
  Set("/surfaces/panel", R"({"kind":"solid","color":"{color.text.primary}"})");
  Selection selection;
  selection.palette = Palette::kDisplayP3;
  const Json document = Section(selection, ThemeSection::kSurfaces);
  EXPECT_EQ(StringOf(document.Find("palette")), "display-p3");
  const Json* surfaces = document.Find("surfaces");
  const Json* bare = surfaces->Find("bare");
  EXPECT_EQ(StringOf(bare->Find("kind")), "none");
  EXPECT_EQ(bare->Find("color"), nullptr);
  EXPECT_EQ(bare->Find("filter"), nullptr);
  const Json* band = surfaces->Find("band");
  EXPECT_EQ(StringOf(band->Find("kind")), "scrim");
  EXPECT_EQ(StringOf(band->Find("color")->Find("space")), "display-p3");
  EXPECT_EQ(NumberOf(band->Find("color")->Find("green")), 0.8);
  EXPECT_EQ(NumberOf(band->Find("color")->Find("alpha")), 0.5);
  const Json* panel = surfaces->Find("panel");
  EXPECT_EQ(StringOf(panel->Find("kind")), "solid");
  EXPECT_EQ(NumberOf(panel->Find("color")->Find("red")), 1);
  const Json* dock = surfaces->Find("dock");
  EXPECT_EQ(StringOf(dock->Find("kind")), "glass");
  EXPECT_EQ(StringOf(dock->Find("filter")), "frost");
  EXPECT_EQ(StringOf(dock->Find("decoration")), "dock_edge");
  EXPECT_EQ(StringOf(dock->Find("tint")->Find("space")), "display-p3");
  EXPECT_EQ(StringOf(dock->Find("fallback")->Find("space")), "display-p3");
  EXPECT_EQ(dock->Find("color"), nullptr);
}

TEST_F(ProjectionTest, ASurfaceColourFollowsAnIntegratorOverride) {
  Selection selection;
  selection.token_overrides["color.surface.elevated"] = R"("#180000")";
  const Json document = Section(selection, ThemeSection::kSurfaces);
  const Json* fallback =
      document.Find("surfaces")->Find("dock")->Find("fallback");
  EXPECT_NEAR(NumberOf(fallback->Find("red")), 0.09412, 1.5e-5);
  EXPECT_EQ(NumberOf(fallback->Find("green")), 0);
}

TEST_F(ProjectionTest, FilterStacksKeepTheirOrderColoursAndFallbacks) {
  Set("/filters/shade",
      R"([{"op":"tint","color":"{color.text.primary}","amount":0.5}])");
  Selection selection;
  selection.palette = Palette::kRec2020;
  const Json document = Section(selection, ThemeSection::kSurfaces);
  const Json* filters = document.Find("filters");
  const Json::Array& ambient =
      ArrayOf(filters->Find("ambient")->Find("operations"));
  ASSERT_EQ(ambient.size(), 4U);
  EXPECT_EQ(StringOf(ambient.at(0).Find("op")), "blur");
  EXPECT_EQ(NumberOf(ambient.at(0).Find("radius_percent")), 6);
  EXPECT_EQ(StringOf(ambient.at(1).Find("op")), "saturate");
  EXPECT_EQ(NumberOf(ambient.at(1).Find("amount")), 1.4);
  EXPECT_EQ(StringOf(ambient.at(3).Find("op")), "vignette");
  EXPECT_EQ(filters->Find("ambient")->Find("effect"), nullptr);
  const Json& tint = ArrayOf(filters->Find("shade")->Find("operations")).at(0);
  EXPECT_EQ(StringOf(tint.Find("color")->Find("space")), "rec2020");
  EXPECT_EQ(NumberOf(tint.Find("amount")), 0.5);
  const Json* refracted = filters->Find("frost_refracted");
  EXPECT_EQ(StringOf(refracted->Find("effect")->Find("name")),
            "cat.lux.effect.refraction");
  EXPECT_EQ(
      NumberOf(refracted->Find("effect")->Find("parameters")->Find("strength")),
      0.4);
  const Json::Array& fallback = ArrayOf(refracted->Find("operations"));
  ASSERT_EQ(fallback.size(), 2U);
  EXPECT_EQ(NumberOf(fallback.at(0).Find("radius_px")), 24);
}

TEST_F(ProjectionTest, ASurfaceThatNamesAnUnknownTokenIsNotRegistered) {
  Set("/surfaces/bare", R"({"kind":"solid","color":"{color.nowhere}"})");
  EXPECT_TRUE(absl::StrContains(Refused(), "theme.token.alias"));
}

TEST_F(ProjectionTest, ASurfaceThatNamesANonColourTokenIsNotRegistered) {
  Set("/surfaces/bare", R"({"kind":"solid","color":"{radius.medium}"})");
  const std::string diagnostics = Refused();
  EXPECT_TRUE(absl::StrContains(diagnostics, "theme.colour.invalid"));
  EXPECT_TRUE(absl::StrContains(diagnostics, "surfaces.bare.color"));
}

TEST_F(ProjectionTest, AFilterTintThatNamesAnUnknownTokenIsNotRegistered) {
  Set("/filters/shade",
      R"([{"op":"tint","color":"{color.nowhere}","amount":0.5}])");
  EXPECT_TRUE(absl::StrContains(Refused(), "theme.token.alias"));
}

TEST_F(ProjectionTest, TheIconSectionHoldsTheDecorationsOfTheTheme) {
  const Json document = Section(Selection{}, ThemeSection::kIcons);
  const Json* decorations = document.Find("decorations");
  ASSERT_NE(decorations, nullptr);
  for (const char* name : {"dock_edge", "seek_ripple", "seek_ripple_wide"}) {
    const Json* drawing = decorations->Find(name);
    ASSERT_NE(drawing, nullptr) << name;
    EXPECT_EQ(ArrayOf(drawing->Find("view_box")).size(), 4U);
    EXPECT_FALSE(ArrayOf(drawing->Find("nodes")).empty());
  }
}

TEST_F(ProjectionTest, AThemeWithAnUnreadableDecorationIsNotRegistered) {
  ThemeFiles files = Files();
  ASSERT_TRUE(files.contains("decorations/dock-edge.svg")) << "fixture";
  files["decorations/dock-edge.svg"] = "<svg";
  std::vector<Diagnostic> diagnostics;
  EXPECT_EQ(ThemeResolver::Create(std::move(files), contract_, diagnostics),
            nullptr);
  EXPECT_TRUE(absl::StrContains(Describe(diagnostics), "dock"))
      << Describe(diagnostics);
}

TEST_F(ProjectionTest, TheFeedPublishesAndSwitchesThePalette) {
  std::vector<Diagnostic> diagnostics;
  std::unique_ptr<ThemeFeed> feed =
      MakeThemeFeed(Create(), Selection{}, diagnostics);
  ASSERT_NE(feed, nullptr) << Describe(diagnostics);
  const SectionBodies first = feed->Bodies();
  EXPECT_FALSE(first.at(static_cast<size_t>(ThemeSection::kTokens)).empty());
  ASSERT_TRUE(
      feed->Select(Palette::kDisplayP3, feed->DefaultContexts(), diagnostics));
  const SectionBodies second = feed->Bodies();
  EXPECT_NE(first.at(0), second.at(0));
  EXPECT_NE(first.at(1), second.at(1));
  EXPECT_EQ(first.at(2), second.at(2));
  EXPECT_NE(first.at(3), second.at(3));
  EXPECT_NE(first.at(4), second.at(4));
  ASSERT_TRUE(
      feed->Select(Palette::kSrgb, feed->DefaultContexts(), diagnostics));
  EXPECT_EQ(feed->Bodies(), first);
}

ThemeFonts TwoFamilies() {
  ThemeFonts fonts;
  fonts.families.push_back(ThemeFontFamily{
      .key = "text",
      .family = "Example Sans",
      .licence = "OFL-1.1",
      .faces = {ThemeFontFace{.file = "fonts/regular.woff2",
                              .weight_low = 400,
                              .weight_high = 700,
                              .italic = false,
                              .bytes = std::string("\x00\x01\xfe\xff", 4)},
                ThemeFontFace{.file = "fonts/italic.woff2",
                              .weight_low = 400,
                              .weight_high = 400,
                              .italic = true,
                              .bytes = "lux"}}});
  fonts.families.push_back(
      ThemeFontFamily{.key = "mono",
                      .family = "Example \"Mono\"",
                      .licence = "MIT",
                      .faces = {ThemeFontFace{.file = "fonts/mono.ttf",
                                              .weight_low = 500,
                                              .weight_high = 500,
                                              .italic = false,
                                              .bytes = "m"}}});
  return fonts;
}

TEST_F(ProjectionTest, ProjectsEveryFaceOfEveryFontWithItsBytesInBase64) {
  EXPECT_EQ(ProjectFonts(TwoFamilies()),
            R"({"fonts":{"mono":{"faces":[{"data":"bQ==","style":"normal",)"
            R"("weight":[500,500]}],"family":"Example \"Mono\""},)"
            R"("text":{"faces":[{"data":"AAH+/w==","style":"normal",)"
            R"("weight":[400,700]},{"data":"bHV4","style":"italic",)"
            R"("weight":[400,400]}],"family":"Example Sans"}}})");
  EXPECT_EQ(ProjectFonts(ThemeFonts{}), kNoFonts);
}

TEST_F(ProjectionTest, TheFeedKeepsItsFontsThroughEverySelection) {
  std::vector<Diagnostic> diagnostics;
  std::unique_ptr<ThemeFeed> feed =
      MakeThemeFeed(Create(), Selection{}, diagnostics, TwoFamilies());
  ASSERT_NE(feed, nullptr) << Describe(diagnostics);
  const auto fonts = static_cast<size_t>(ThemeSection::kFonts);
  EXPECT_EQ(feed->Bodies().at(fonts), ProjectFonts(TwoFamilies()));
  ASSERT_TRUE(
      feed->Select(Palette::kDisplayP3, feed->DefaultContexts(), diagnostics));
  EXPECT_EQ(feed->Bodies().at(fonts), ProjectFonts(TwoFamilies()));
}

class MarkingSanitiser final : public FontSanitiser {
 public:
  [[nodiscard]] FontOutcome Sanitise(std::string_view stored,
                                     FontMode mode) const override {
    static_cast<void>(mode);
    return FontOutcome{.ok = true,
                       .bytes = "clean:" + std::string(stored),
                       .rule = {},
                       .message = {}};
  }
};

TEST_F(ProjectionTest, ARuntimeBundlePublishesOnlySanitisedFonts) {
  std::vector<Diagnostic> diagnostics;
  const std::optional<std::string> bundle = PackBundle(Files(), diagnostics);
  ASSERT_TRUE(bundle.has_value()) << Describe(diagnostics);
  const MarkingSanitiser sanitiser;
  const std::unique_ptr<ThemeFeed> checked =
      LoadThemeBundle(*bundle, contract_, Selection{}, diagnostics, &sanitiser);
  ASSERT_NE(checked, nullptr) << Describe(diagnostics);
  const auto fonts = static_cast<size_t>(ThemeSection::kFonts);
  EXPECT_TRUE(absl::StrContains(
      checked->Bodies().at(fonts),
      absl::StrCat(R"("data":")", absl::Base64Escape("clean:x"), "\"")));

  diagnostics.clear();
  const std::unique_ptr<ThemeFeed> unchecked =
      LoadThemeBundle(*bundle, contract_, Selection{}, diagnostics);
  ASSERT_NE(unchecked, nullptr) << Describe(diagnostics);
  EXPECT_EQ(unchecked->Bodies().at(fonts), kNoFonts);
  EXPECT_TRUE(testing_support::HasRule(
      diagnostics, "font_sanitiser_unavailable", Severity::kWarning))
      << Describe(diagnostics);
}

TEST_F(ProjectionTest, TheFeedSelectsTheLayoutOfAClass) {
  std::vector<Diagnostic> diagnostics;
  std::unique_ptr<ThemeFeed> feed =
      MakeThemeFeed(Create(), Selection{}, diagnostics);
  ASSERT_NE(feed, nullptr) << Describe(diagnostics);
  const std::shared_ptr<const ThemeLayout> mobile =
      feed->SelectLayout("mobile", "", diagnostics);
  ASSERT_NE(mobile, nullptr) << Describe(diagnostics);
  EXPECT_EQ(mobile->name, "hybrid");
  EXPECT_EQ(feed->SelectLayout("mobile", "hybrid", diagnostics), mobile);
  EXPECT_EQ(feed->SelectLayout("desktop", "hybrid", diagnostics), nullptr);
  EXPECT_EQ(feed->SelectLayout("watch", "", diagnostics), nullptr);
}

TEST_F(ProjectionTest, TheFeedKeepsItsDefaultContexts) {
  Selection selection;
  selection.contexts.scheme = "light";
  std::vector<Diagnostic> diagnostics;
  std::unique_ptr<ThemeFeed> feed =
      MakeThemeFeed(Create(), selection, diagnostics);
  ASSERT_NE(feed, nullptr) << Describe(diagnostics);
  Contexts contexts = feed->DefaultContexts();
  EXPECT_EQ(contexts, selection.contexts);
  contexts.scheme = "dark";
  ASSERT_TRUE(feed->Select(Palette::kSrgb, contexts, diagnostics));
  EXPECT_EQ(feed->DefaultContexts(), selection.contexts);
}

TEST_F(ProjectionTest, ALightSelectionCarriesTheDarkValuesThatDiffer) {
  ThemeFiles files = Files();
  ASSERT_TRUE(files.contains("tokens/scheme-light.tokens.json")) << "fixture";
  files["tokens/scheme-light.tokens.json"] = kLighterSchemeTokens;
  std::vector<Diagnostic> diagnostics;
  std::unique_ptr<ThemeFeed> feed = MakeThemeFeed(
      ThemeResolver::Create(std::move(files), contract_, diagnostics),
      Selection{}, diagnostics);
  ASSERT_NE(feed, nullptr) << Describe(diagnostics);
  const auto tokens = static_cast<size_t>(ThemeSection::kTokens);
  const auto surfaces = static_cast<size_t>(ThemeSection::kSurfaces);
  const SectionBodies dark = feed->Bodies();
  EXPECT_EQ(Parsed(dark.at(tokens)).Find("media"), nullptr);
  EXPECT_EQ(Parsed(dark.at(surfaces)).Find("media"), nullptr);

  Contexts light = feed->DefaultContexts();
  light.scheme = "light";
  ASSERT_TRUE(feed->Select(Palette::kSrgb, light, diagnostics));
  const Json shown = Parsed(feed->Bodies().at(tokens));
  EXPECT_EQ(KeysOf(shown.Find("media")),
            (std::vector<std::string>{"color.surface.elevated",
                                      "color.text.secondary",
                                      "player.ad.band.background"}));
  const Json dark_tokens = Parsed(dark.at(tokens));
  for (const std::string& name : KeysOf(shown.Find("media"))) {
    EXPECT_EQ(
        base::SerializeCanonicalJson(*shown.Find("media")->Find(name))
            .value_or("media"),
        base::SerializeCanonicalJson(*dark_tokens.Find("tokens")->Find(name))
            .value_or("dark"))
        << name;
  }
  const Json shown_surfaces = Parsed(feed->Bodies().at(surfaces));
  EXPECT_EQ(KeysOf(shown_surfaces.Find("media")),
            std::vector<std::string>{"dock"});

  ASSERT_TRUE(
      feed->Select(Palette::kSrgb, feed->DefaultContexts(), diagnostics));
  EXPECT_EQ(feed->Bodies(), dark);
}

TEST_F(ProjectionTest, AThemeWithoutADarkSchemeCarriesNoDarkValues) {
  Set("/schemes", R"(["light"])");
  Selection selection;
  selection.contexts.scheme = "light";
  std::vector<Diagnostic> diagnostics;
  std::unique_ptr<ThemeFeed> feed =
      MakeThemeFeed(Create(), selection, diagnostics);
  ASSERT_NE(feed, nullptr) << Describe(diagnostics);
  EXPECT_EQ(
      Parsed(feed->Bodies().at(static_cast<size_t>(ThemeSection::kTokens)))
          .Find("media"),
      nullptr);
}

TEST_F(ProjectionTest, ASectionThatCannotBeReadGainsNoDarkValues) {
  const std::string body = R"({"tokens":{"a":1}})";
  EXPECT_EQ(WithMediaValues(body, "{", "tokens"), body);
  EXPECT_EQ(WithMediaValues("[", body, "tokens"), "[");
  EXPECT_EQ(WithMediaValues("[]", body, "tokens"), "[]");
  EXPECT_EQ(WithMediaValues(body, R"({"tokens":[]})", "tokens"), body);
  EXPECT_EQ(WithMediaValues(body, body, "tokens"), body);
  EXPECT_EQ(WithMediaValues(body, R"({"tokens":{"a":2}})", "tokens"),
            R"({"media":{"a":2},"tokens":{"a":1}})");
}

TEST_F(ProjectionTest, TheFeedRefusesAMissingResolver) {
  std::vector<Diagnostic> diagnostics;
  EXPECT_EQ(MakeThemeFeed(nullptr, Selection{}, diagnostics), nullptr);
}

TEST_F(ProjectionTest, TheFeedKeepsItsBodiesWhenASelectionFails) {
  Selection bad;
  bad.token_overrides["color.accent.played"] = R"("{color.nowhere}")";
  std::vector<Diagnostic> diagnostics;
  EXPECT_EQ(MakeThemeFeed(Create(), bad, diagnostics), nullptr);
  EXPECT_FALSE(diagnostics.empty());
}

}
}
