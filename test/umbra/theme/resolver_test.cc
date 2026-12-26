#include "umbra/theme/resolver.h"

#include <algorithm>
#include <cstddef>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "gtest/gtest.h"
#include "manifest_test_support.h"
#include "penumbra/interface/port_types.h"
#include "theme_test_support.h"
#include "umbra/base/json.h"
#include "umbra/theme/colour.h"
#include "umbra/theme/contract.h"
#include "umbra/theme/layout.h"
#include "umbra/theme/theme_files.h"
#include "umbra/theme/video_filter.h"

namespace umbra::theme {
namespace {

using manifest_testing::Edit;
using manifest_testing::FilesFor;
using manifest_testing::Node;
using manifest_testing::Parse;
using manifest_testing::ReadText;
using manifest_testing::Render;
using manifest_testing::Serialise;
using testing_support::Describe;
using testing_support::HasRule;

std::string Quote(const std::string& hex) { return "\"" + hex + "\""; }

std::map<std::string, std::string> PassingColours() {
  return {{"color.surface.base", Quote("#101010")},
          {"color.surface.elevated", Quote("#1c1c1c")},
          {"color.text.primary", Quote("#ffffff")},
          {"color.text.secondary", Quote("#d0d0d0")},
          {"color.control.background", Quote("#202020")},
          {"color.control.foreground", Quote("#ffffff")},
          {"color.control.hover", Quote("#303030")},
          {"color.control.pressed", Quote("#101010")},
          {"color.control.disabled", Quote("#404040")},
          {"color.text.disabled", Quote("#808080")},
          {"color.focus.ring", Quote("#80c0ff")}};
}

std::string TokenType(const Contract& contract, const std::string& name) {
  if (const auto semantic = contract.semantic_tokens.find(name);
      semantic != contract.semantic_tokens.end()) {
    return semantic->second;
  }
  if (const auto component = contract.component_tokens.find(name);
      component != contract.component_tokens.end()) {
    return component->second;
  }
  return "color";
}

std::string TokenFileText(const std::map<std::string, std::string>& values,
                          const Contract& contract) {
  Node root;
  for (const auto& [name, value] : values) {
    manifest_testing::Insert(root, name, TokenType(contract, name), value);
  }
  return Render(root);
}

class ResolverTest : public testing::Test {
 protected:
  void SetUp() override {
    contract_ = EmbeddedContract();
    manifest_ = Parse(
        ReadText(absl::StrCat(LUX_THEME_FIXTURES, "/harbour.theme.json")));
    Edit(manifest_, "set", "/options/dock/tokens",
         Parse(R"({"bare":["tokens/dock-bare.tokens.json"]})"));
    colours_ = PassingColours();
  }

  [[nodiscard]] ThemeFiles Files() const {
    ThemeFiles files = FilesFor(Serialise(manifest_), contract_, colours_);
    for (const auto& [path, values] : overlays_) {
      files[path] = TokenFileText(values, contract_);
    }
    return files;
  }

  std::unique_ptr<ThemeResolver> Create(std::vector<Diagnostic>& diagnostics) {
    return ThemeResolver::Create(Files(), contract_, diagnostics);
  }

  std::unique_ptr<ThemeResolver> Create() {
    std::vector<Diagnostic> diagnostics;
    std::unique_ptr<ThemeResolver> resolver = Create(diagnostics);
    EXPECT_NE(resolver, nullptr) << Describe(diagnostics);
    return resolver;
  }

  Contract contract_;
  base::JsonValue manifest_;
  std::map<std::string, std::string> colours_;
  std::map<std::string, std::map<std::string, std::string>> overlays_;
};

const ResolvedToken& Token(const ResolvedTheme& theme,
                           const std::string& name) {
  static const ResolvedToken kMissing;
  const auto found = theme.tokens.find(name);
  EXPECT_NE(found, theme.tokens.end()) << name;
  return found == theme.tokens.end() ? kMissing : found->second;
}

bool HasMessage(const std::vector<Diagnostic>& diagnostics,
                const std::string& rule, const std::string& fragment) {
  return std::ranges::any_of(diagnostics, [&](const Diagnostic& diagnostic) {
    return diagnostic.rule == rule &&
           absl::StrContains(diagnostic.message, fragment);
  });
}

bool SameTheme(const ResolvedTheme& first, const ResolvedTheme& second) {
  if (first.tokens.size() != second.tokens.size() ||
      first.options != second.options) {
    return false;
  }
  return std::ranges::all_of(first.tokens, [&](const auto& entry) {
    const auto other = second.tokens.find(entry.first);
    return other != second.tokens.end() &&
           other->second.type == entry.second.type &&
           other->second.colours == entry.second.colours &&
           Serialise(other->second.value) == Serialise(entry.second.value);
  });
}

Selection Defaults() { return Selection{}; }

TEST_F(ResolverTest, RegistersAThemeWhoseEveryContextPassesContrast) {
  std::vector<Diagnostic> diagnostics;
  const std::unique_ptr<ThemeResolver> resolver = Create(diagnostics);
  ASSERT_NE(resolver, nullptr) << Describe(diagnostics);
  EXPECT_FALSE(HasErrors(diagnostics)) << Describe(diagnostics);
  EXPECT_EQ(resolver->Current(), nullptr);
}

TEST_F(ResolverTest, AnErrorIsReportedAfterWarningsHaveFilledTheList) {
  for (const std::string name : {"color.text.primary", "color.text.secondary",
                                 "color.control.foreground"}) {
    colours_[name] = Quote("#9a9a9a");
  }
  overlays_["tokens/scheme-light.tokens.json"] = {
      {"color.text.primary", Quote("#101010")}};
  std::vector<Diagnostic> diagnostics;
  EXPECT_EQ(Create(diagnostics), nullptr);
  EXPECT_EQ(diagnostics.size(), kMaxDiagnostics + 1);
  EXPECT_TRUE(
      HasRule(diagnostics, "theme.diagnostics.truncated", Severity::kWarning));
  EXPECT_TRUE(HasRule(diagnostics, "theme.contrast.error"))
      << Describe(diagnostics);
}

TEST_F(ResolverTest, EveryFixtureThemeRegistersAndSelectsInAllThreePalettes) {
  colours_["color.accent.played"] = Quote("#80c0ff");
  for (const std::string name : {"harbour", "slate", "thread"}) {
    SCOPED_TRACE(name);
    const ThemeFiles files = FilesFor(
        ReadText(absl::StrCat(LUX_THEME_FIXTURES, "/", name, ".theme.json")),
        contract_, colours_);
    std::vector<Diagnostic> diagnostics;
    const std::unique_ptr<ThemeResolver> resolver =
        ThemeResolver::Create(files, contract_, diagnostics);
    ASSERT_NE(resolver, nullptr) << Describe(diagnostics);
    EXPECT_FALSE(HasErrors(diagnostics)) << Describe(diagnostics);
    for (const Palette palette : kPalettes) {
      Selection selection = Defaults();
      selection.palette = palette;
      ASSERT_TRUE(resolver->Select(selection, diagnostics))
          << Describe(diagnostics);
      ASSERT_NE(resolver->Current(), nullptr);
      EXPECT_EQ(resolver->Current()->palette, palette);
    }
  }
}

TEST_F(ResolverTest, PublishesAnImmutableSnapshotOnSelection) {
  const std::unique_ptr<ThemeResolver> resolver = Create();
  ASSERT_NE(resolver, nullptr);
  std::vector<Diagnostic> diagnostics;
  ASSERT_TRUE(resolver->Select(Defaults(), diagnostics))
      << Describe(diagnostics);
  const std::shared_ptr<const ResolvedTheme> theme = resolver->Current();
  ASSERT_NE(theme, nullptr);
  EXPECT_EQ(theme->id, "cat.lux.theme.harbour");
  EXPECT_EQ(theme->palette, Palette::kSrgb);
  const ResolvedToken text = Token(*theme, "color.text.primary");
  EXPECT_EQ(text.type, "color");
  ASSERT_EQ(text.colours.size(), 1U);
  EXPECT_EQ(text.colours[0],
            (Rgba{.red = 1, .green = 1, .blue = 1, .alpha = 1}));
  EXPECT_EQ(Token(*theme, "radius.medium").type, "dimension");
  EXPECT_TRUE(Token(*theme, "radius.medium").colours.empty());
}

const base::JsonValue& Setting(const ResolvedTheme& theme,
                               const std::string& key) {
  static const base::JsonValue kMissing;
  const auto found = theme.settings.find(key);
  EXPECT_NE(found, theme.settings.end()) << key;
  return found == theme.settings.end() ? kMissing : found->second;
}

TEST_F(ResolverTest, PublishesEachFilterStackInListOrder) {
  const std::unique_ptr<ThemeResolver> resolver = Create();
  ASSERT_NE(resolver, nullptr);
  std::vector<Diagnostic> diagnostics;
  const std::shared_ptr<const ResolvedTheme> theme =
      resolver->Resolve(Defaults(), diagnostics);
  ASSERT_NE(theme, nullptr) << Describe(diagnostics);
  using Kind = penumbra::VideoFilterKind;

  const PortFilterStack ambient =
      ToVideoFilterStack(theme->filters.at("ambient"), theme->palette);
  EXPECT_FALSE(ambient.blur_radius_px.has_value());
  EXPECT_FLOAT_EQ(ambient.filter.blur_percent, 6.0F);
  ASSERT_EQ(ambient.filter.operation_count, 3);
  EXPECT_EQ(ambient.filter.operations[0].kind, Kind::kSaturate);
  EXPECT_FLOAT_EQ(ambient.filter.operations[0].amount, 1.4F);
  EXPECT_EQ(ambient.filter.operations[1].kind, Kind::kBrightness);
  EXPECT_EQ(ambient.filter.operations[2].kind, Kind::kVignette);

  const PortFilterStack frost =
      ToVideoFilterStack(theme->filters.at("frost"), theme->palette);
  EXPECT_EQ(frost.blur_radius_px, 24.0);
  ASSERT_EQ(frost.filter.operation_count, 2);
  EXPECT_EQ(frost.filter.operations[1].kind, Kind::kNoise);
}

TEST_F(ResolverTest, CarriesARegisteredEffectBesideItsFallback) {
  const std::unique_ptr<ThemeResolver> resolver = Create();
  ASSERT_NE(resolver, nullptr);
  std::vector<Diagnostic> diagnostics;
  const std::shared_ptr<const ResolvedTheme> theme =
      resolver->Resolve(Defaults(), diagnostics);
  ASSERT_NE(theme, nullptr) << Describe(diagnostics);
  const PortFilterStack stack =
      ToVideoFilterStack(theme->filters.at("frost_refracted"), theme->palette);
  EXPECT_EQ(stack.blur_radius_px, 24.0);
  ASSERT_EQ(stack.filter.operation_count, 1);
  EXPECT_EQ(stack.filter.operations[0].kind,
            penumbra::VideoFilterKind::kSaturate);
  EXPECT_EQ(stack.filter.effect,
            (penumbra::VideoFilterEffect{
                .name = "cat.lux.effect.refraction",
                .parameters = {{.name = "strength", .value = 0.4F}}}));
  EXPECT_EQ(ToVideoFilterStack(theme->filters.at("ambient"), theme->palette)
                .filter.effect,
            penumbra::VideoFilterEffect{});
}

TEST_F(ResolverTest, AnAmbientEffectKeepsItsParametersInNameOrder) {
  Edit(manifest_, "set", "/filters/ambient",
       Parse(R"([{"op":"effect","name":"cat.lux.effect.glow",)"
             R"("parameters":{"spread":2,"amount":0.5},)"
             R"("fallback":[{"op":"blur","radius_percent":6},)"
             R"({"op":"saturate","amount":1.4}]}])"));
  const std::unique_ptr<ThemeResolver> resolver = Create();
  ASSERT_NE(resolver, nullptr);
  std::vector<Diagnostic> diagnostics;
  const std::shared_ptr<const ResolvedTheme> theme =
      resolver->Resolve(Defaults(), diagnostics);
  ASSERT_NE(theme, nullptr) << Describe(diagnostics);
  const PortFilterStack stack =
      ToVideoFilterStack(theme->filters.at("ambient"), theme->palette);
  EXPECT_FALSE(stack.blur_radius_px.has_value());
  EXPECT_FLOAT_EQ(stack.filter.blur_percent, 6.0F);
  ASSERT_EQ(stack.filter.operation_count, 1);
  EXPECT_EQ(stack.filter.effect,
            (penumbra::VideoFilterEffect{
                .name = "cat.lux.effect.glow",
                .parameters = {{.name = "amount", .value = 0.5F},
                               {.name = "spread", .value = 2.0F}}}));
}

TEST_F(ResolverTest, ResolvesATintThroughATokenInTheSelectedPalette) {
  colours_["color.surface.overlay"] = Quote("#203040");
  Edit(manifest_, "set", "/filters/ambient",
       Parse(R"([{"op":"tint","color":"{color.surface.overlay}",)"
             R"("amount":0.25}])"));
  const std::unique_ptr<ThemeResolver> resolver = Create();
  ASSERT_NE(resolver, nullptr);
  std::vector<Diagnostic> diagnostics;
  const std::shared_ptr<const ResolvedTheme> theme =
      resolver->Resolve(Defaults(), diagnostics);
  ASSERT_NE(theme, nullptr) << Describe(diagnostics);
  const penumbra::VideoFilterStack filter =
      ToVideoFilterStack(theme->filters.at("ambient"), theme->palette).filter;
  ASSERT_EQ(filter.operation_count, 1);
  EXPECT_FLOAT_EQ(filter.operations[0].amount, 0.25F);
  EXPECT_EQ(filter.operations[0].colour,
            (penumbra::VideoColour{
                .red = 0x20, .green = 0x30, .blue = 0x40, .alpha = 255}));
}

TEST_F(ResolverTest, PublishesTheThemeLayerSettingsWithTheNamedMembers) {
  const std::unique_ptr<ThemeResolver> resolver = Create();
  ASSERT_NE(resolver, nullptr);
  std::vector<Diagnostic> diagnostics;
  const std::shared_ptr<const ResolvedTheme> theme =
      resolver->Resolve(Defaults(), diagnostics);
  ASSERT_NE(theme, nullptr) << Describe(diagnostics);
  EXPECT_EQ(Serialise(Setting(*theme, "ui.video.fit")), R"("cover")");
  EXPECT_EQ(Serialise(Setting(*theme, "ui.progress.rest")), R"("line")");
  EXPECT_EQ(Serialise(Setting(*theme, "ui.surface.glass.enabled")), "true");
}

TEST_F(ResolverTest, ALeftOutFitLeavesTheKeyToTheLowerLayers) {
  Edit(manifest_, "remove", "/fit", base::JsonValue());
  const std::unique_ptr<ThemeResolver> resolver = Create();
  ASSERT_NE(resolver, nullptr);
  std::vector<Diagnostic> diagnostics;
  const std::shared_ptr<const ResolvedTheme> theme =
      resolver->Resolve(Defaults(), diagnostics);
  ASSERT_NE(theme, nullptr) << Describe(diagnostics);
  EXPECT_FALSE(theme->settings.contains("ui.video.fit"));
}

TEST_F(ResolverTest, OptionValuesOverlayTheThemeSettings) {
  overlays_["tokens/dock-bare.tokens.json"] = {
      {"color.accent.played", Quote("#aa00aa")}};
  const std::unique_ptr<ThemeResolver> resolver = Create();
  ASSERT_NE(resolver, nullptr);
  std::vector<Diagnostic> diagnostics;
  Selection bare = Defaults();
  bare.options = {"dock=bare"};
  const std::shared_ptr<const ResolvedTheme> theme =
      resolver->Resolve(bare, diagnostics);
  ASSERT_NE(theme, nullptr) << Describe(diagnostics);
  EXPECT_EQ(Serialise(Setting(*theme, "ui.surface.glass.enabled")), "false");
  EXPECT_EQ(Serialise(Setting(*theme, "ui.video.fit")), R"("cover")");
}

TEST_F(ResolverTest, EmitsOnlyTheSelectedPalette) {
  const std::unique_ptr<ThemeResolver> resolver = Create();
  ASSERT_NE(resolver, nullptr);
  colours_["color.accent.played"] =
      R"({"colorSpace":"display-p3","components":[0.2,0.8,0.4]})";
  const std::unique_ptr<ThemeResolver> wide = Create();
  ASSERT_NE(wide, nullptr);
  std::vector<Diagnostic> diagnostics;
  const Selection srgb = Defaults();
  Selection p3 = Defaults();
  p3.palette = Palette::kDisplayP3;
  const std::shared_ptr<const ResolvedTheme> narrow_theme =
      wide->Resolve(srgb, diagnostics);
  const std::shared_ptr<const ResolvedTheme> wide_theme =
      wide->Resolve(p3, diagnostics);
  ASSERT_NE(narrow_theme, nullptr);
  ASSERT_NE(wide_theme, nullptr);
  const Rgba& in_srgb = Token(*narrow_theme, "color.accent.played").colours[0];
  const Rgba& in_p3 = Token(*wide_theme, "color.accent.played").colours[0];
  EXPECT_NEAR(in_srgb.green, 0.80323, 1.5e-5);
  EXPECT_EQ(in_p3.red, 0.2);
  EXPECT_EQ(in_p3.green, 0.8);
  EXPECT_EQ(in_p3.blue, 0.4);
  EXPECT_EQ(wide_theme->palette, Palette::kDisplayP3);
}

TEST_F(ResolverTest, AppliesOverlaysInTheDocumentedOrder) {
  overlays_["tokens/accent-amber.tokens.json"] = {
      {"color.accent.played", Quote("#00aa00")}};
  overlays_["tokens/scheme-light.tokens.json"] = {
      {"color.accent.played", Quote("#0000aa")}};
  overlays_["tokens/contrast-high.tokens.json"] = {
      {"color.accent.played", Quote("#aa0000")}};
  overlays_["tokens/density-tv.tokens.json"] = {
      {"color.accent.played", Quote("#aaaa00")}};
  colours_["color.accent.played"] = Quote("#111111");
  const std::unique_ptr<ThemeResolver> resolver = Create();
  ASSERT_NE(resolver, nullptr);
  const auto accent = [&](const Selection& selection) {
    std::vector<Diagnostic> diagnostics;
    const std::shared_ptr<const ResolvedTheme> theme =
        resolver->Resolve(selection, diagnostics);
    EXPECT_NE(theme, nullptr) << Describe(diagnostics);
    return theme == nullptr ? Rgba{}
                            : Token(*theme, "color.accent.played").colours[0];
  };
  Selection selection = Defaults();
  EXPECT_NEAR(accent(selection).red, 17.0 / 255, 1e-5);
  selection.options = {"accent=amber"};
  EXPECT_NEAR(accent(selection).green, 170.0 / 255, 1e-5);
  selection.contexts.scheme = "light";
  EXPECT_NEAR(accent(selection).blue, 170.0 / 255, 1e-5);
  selection.contexts.high_contrast = true;
  EXPECT_NEAR(accent(selection).red, 170.0 / 255, 1e-5);
  selection.contexts.density = "tv";
  EXPECT_NEAR(accent(selection).red, 170.0 / 255, 1e-5);
  EXPECT_NEAR(accent(selection).green, 170.0 / 255, 1e-5);
}

TEST_F(ResolverTest, OptionOverlaysApplyInAscendingNameOrderWhateverTheInput) {
  overlays_["tokens/accent-amber.tokens.json"] = {
      {"color.accent.played", Quote("#00aa00")}};
  overlays_["tokens/dock-bare.tokens.json"] = {
      {"color.accent.played", Quote("#aa00aa")}};
  const std::unique_ptr<ThemeResolver> resolver = Create();
  ASSERT_NE(resolver, nullptr);
  Selection forward = Defaults();
  forward.options = {"accent=amber", "dock=bare"};
  Selection backward = Defaults();
  backward.options = {"dock=bare", "accent=amber"};
  std::vector<Diagnostic> diagnostics;
  const std::shared_ptr<const ResolvedTheme> first =
      resolver->Resolve(forward, diagnostics);
  const std::shared_ptr<const ResolvedTheme> second =
      resolver->Resolve(backward, diagnostics);
  ASSERT_NE(first, nullptr) << Describe(diagnostics);
  ASSERT_NE(second, nullptr);
  EXPECT_TRUE(SameTheme(*first, *second));
  EXPECT_NEAR(Token(*first, "color.accent.played").colours[0].blue, 170.0 / 255,
              1e-5);
  EXPECT_NEAR(Token(*first, "color.accent.played").colours[0].green, 0, 1e-5);
}

TEST_F(ResolverTest, HandlesOptionEntriesByTheirRules) {
  const std::unique_ptr<ThemeResolver> resolver = Create();
  ASSERT_NE(resolver, nullptr);
  std::vector<Diagnostic> diagnostics;
  Selection selection = Defaults();
  selection.options = {"unknown=anything", "accent=amber"};
  const std::shared_ptr<const ResolvedTheme> kept =
      resolver->Resolve(selection, diagnostics);
  ASSERT_NE(kept, nullptr) << Describe(diagnostics);
  EXPECT_EQ(kept->options.at("accent"), "amber");
  EXPECT_EQ(kept->options.at("dock"), "floating");
  EXPECT_FALSE(kept->options.contains("unknown"));

  selection.options = {"accent=amber", "accent=blue"};
  diagnostics.clear();
  EXPECT_EQ(resolver->Resolve(selection, diagnostics), nullptr);
  EXPECT_TRUE(HasRule(diagnostics, "theme.option.duplicate"));

  selection.options = {"accent=purple"};
  diagnostics.clear();
  EXPECT_EQ(resolver->Resolve(selection, diagnostics), nullptr);
  EXPECT_TRUE(HasRule(diagnostics, "theme.option.value"));

  selection.options = {"accent"};
  diagnostics.clear();
  EXPECT_EQ(resolver->Resolve(selection, diagnostics), nullptr);
  EXPECT_TRUE(HasRule(diagnostics, "theme.option.entry"));

  selection.options = {"other=1", "other=2"};
  diagnostics.clear();
  EXPECT_NE(resolver->Resolve(selection, diagnostics), nullptr)
      << Describe(diagnostics);
}

TEST_F(ResolverTest, RejectsContextsTheThemeDoesNotOffer) {
  Edit(manifest_, "set", "/schemes", Parse(R"(["dark"])"));
  const std::unique_ptr<ThemeResolver> resolver = Create();
  ASSERT_NE(resolver, nullptr);
  Selection selection = Defaults();
  selection.contexts.scheme = "light";
  std::vector<Diagnostic> diagnostics;
  EXPECT_EQ(resolver->Resolve(selection, diagnostics), nullptr);
  EXPECT_TRUE(HasRule(diagnostics, "theme.context.scheme"));
  selection.contexts.scheme = "dark";
  selection.contexts.density = "watch";
  diagnostics.clear();
  EXPECT_EQ(resolver->Resolve(selection, diagnostics), nullptr);
  EXPECT_TRUE(HasRule(diagnostics, "theme.context.density"));
}

TEST_F(ResolverTest, ComponentTokensFollowTheirDefaultAliasUnlessThemed) {
  colours_["color.control.hover"] = Quote("#303030");
  const std::unique_ptr<ThemeResolver> resolver = Create();
  ASSERT_NE(resolver, nullptr);
  std::vector<Diagnostic> diagnostics;
  std::shared_ptr<const ResolvedTheme> theme =
      resolver->Resolve(Defaults(), diagnostics);
  ASSERT_NE(theme, nullptr) << Describe(diagnostics);
  EXPECT_EQ(Token(*theme, "player.button.background.hover").colours,
            Token(*theme, "color.control.hover").colours);

  Selection selection = Defaults();
  selection.token_overrides["player.button.background.hover"] =
      Quote("#282828");
  theme = resolver->Resolve(selection, diagnostics);
  ASSERT_NE(theme, nullptr) << Describe(diagnostics);
  EXPECT_NE(Token(*theme, "player.button.background.hover").colours,
            Token(*theme, "color.control.hover").colours);
}

TEST_F(ResolverTest, ReadsDtcgRootTokensOfAGroup) {
  ThemeFiles files = Files();
  files["tokens/accent-amber.tokens.json"] =
      R"({"player":{"button":{"background":{"$type":"color",)"
      R"("$root":{"$value":"#282828"}}}}})";
  std::vector<Diagnostic> diagnostics;
  const std::unique_ptr<ThemeResolver> resolver =
      ThemeResolver::Create(std::move(files), contract_, diagnostics);
  ASSERT_NE(resolver, nullptr) << Describe(diagnostics);
  Selection selection = Defaults();
  selection.options = {"accent=amber"};
  const std::shared_ptr<const ResolvedTheme> theme =
      resolver->Resolve(selection, diagnostics);
  ASSERT_NE(theme, nullptr) << Describe(diagnostics);
  EXPECT_NEAR(Token(*theme, "player.button.background").colours[0].red,
              40.0 / 255, 1e-5);
}

TEST_F(ResolverTest, ResolvesAliasesAndReportsBrokenChains) {
  const std::unique_ptr<ThemeResolver> resolver = Create();
  ASSERT_NE(resolver, nullptr);
  Selection selection = Defaults();
  selection.token_overrides["color.accent.played"] =
      R"("{color.text.primary}")";
  std::vector<Diagnostic> diagnostics;
  const std::shared_ptr<const ResolvedTheme> theme =
      resolver->Resolve(selection, diagnostics);
  ASSERT_NE(theme, nullptr) << Describe(diagnostics);
  EXPECT_EQ(Token(*theme, "color.accent.played").colours,
            Token(*theme, "color.text.primary").colours);

  selection.token_overrides["color.accent.played"] =
      R"("{color.border.subtle}")";
  selection.token_overrides["color.border.subtle"] =
      R"("{color.accent.played}")";
  diagnostics.clear();
  EXPECT_EQ(resolver->Resolve(selection, diagnostics), nullptr);
  EXPECT_TRUE(HasRule(diagnostics, "theme.alias.cycle"))
      << Describe(diagnostics);

  selection.token_overrides = {{"color.accent.played", R"("{color.nowhere}")"}};
  diagnostics.clear();
  EXPECT_EQ(resolver->Resolve(selection, diagnostics), nullptr);
  EXPECT_TRUE(HasRule(diagnostics, "theme.token.alias"));
}

TEST_F(ResolverTest, RejectsAShadowThatExpandsIntoItself) {
  const std::unique_ptr<ThemeResolver> resolver = Create();
  ASSERT_NE(resolver, nullptr);
  Selection selection = Defaults();
  selection.token_overrides["elevation.panel"] =
      R"({"color":"{color.text.primary}",)"
      R"("offsetX":"{elevation.panel}","offsetY":{"value":1,"unit":"px"},)"
      R"("blur":{"value":1,"unit":"px"},"spread":{"value":0,"unit":"px"}})";
  std::vector<Diagnostic> diagnostics;
  EXPECT_EQ(resolver->Resolve(selection, diagnostics), nullptr);
  EXPECT_TRUE(HasRule(diagnostics, "theme.alias.cycle") ||
              HasRule(diagnostics, "theme.override.value"))
      << Describe(diagnostics);
}

TEST_F(ResolverTest, ChecksTheResolvedValueAgainstTheTokenType) {
  const std::unique_ptr<ThemeResolver> resolver = Create();
  ASSERT_NE(resolver, nullptr);
  Selection selection = Defaults();
  selection.token_overrides["radius.medium"] = R"("{color.text.primary}")";
  std::vector<Diagnostic> diagnostics;
  EXPECT_EQ(resolver->Resolve(selection, diagnostics), nullptr);
  EXPECT_TRUE(HasRule(diagnostics, "theme.token.value"))
      << Describe(diagnostics);
}

TEST_F(ResolverTest, ChecksIntegratorOverridesBeforeUsingThem) {
  const std::unique_ptr<ThemeResolver> resolver = Create();
  ASSERT_NE(resolver, nullptr);
  Selection selection = Defaults();
  selection.token_overrides = {{"color.nowhere", Quote("#ffffff")}};
  std::vector<Diagnostic> diagnostics;
  EXPECT_EQ(resolver->Resolve(selection, diagnostics), nullptr);
  EXPECT_TRUE(HasRule(diagnostics, "theme.override.unknown"));

  selection.token_overrides = {{"color.text.primary", "{"}};
  diagnostics.clear();
  EXPECT_EQ(resolver->Resolve(selection, diagnostics), nullptr);
  EXPECT_TRUE(HasRule(diagnostics, "theme.override.json"));

  selection.token_overrides = {{"color.text.primary", "12"}};
  diagnostics.clear();
  EXPECT_EQ(resolver->Resolve(selection, diagnostics), nullptr);
  EXPECT_TRUE(HasRule(diagnostics, "theme.override.value"));

  selection.token_overrides = {
      {"color.text.primary", R"({"colorSpace":"srgb","components":[2,0,0]})"}};
  diagnostics.clear();
  EXPECT_EQ(resolver->Resolve(selection, diagnostics), nullptr);
  EXPECT_TRUE(HasRule(diagnostics, "theme.override.value") ||
              HasRule(diagnostics, "theme.colour.invalid"))
      << Describe(diagnostics);

  selection.token_overrides = {{"color.text.secondary", Quote("#e0e0e0")}};
  diagnostics.clear();
  const std::shared_ptr<const ResolvedTheme> theme =
      resolver->Resolve(selection, diagnostics);
  ASSERT_NE(theme, nullptr) << Describe(diagnostics);
  EXPECT_NEAR(Token(*theme, "color.text.secondary").colours[0].red, 224.0 / 255,
              1e-5);
}

TEST_F(ResolverTest, AFontFamilyTokenNamesABundledFont) {
  const std::string token = "typography.font_family.ui";
  colours_[token] = R"(["text","inherit","system"])";
  const std::unique_ptr<ThemeResolver> resolver = Create();
  ASSERT_NE(resolver, nullptr);

  Selection selection = Defaults();
  std::vector<Diagnostic> diagnostics;
  std::shared_ptr<const ResolvedTheme> theme =
      resolver->Resolve(selection, diagnostics);
  ASSERT_NE(theme, nullptr) << Describe(diagnostics);
  EXPECT_EQ(Serialise(Token(*theme, token).value),
            R"(["text","inherit","system"])");

  selection.token_overrides[token] = R"(["text","system"])";
  theme = resolver->Resolve(selection, diagnostics);
  ASSERT_NE(theme, nullptr) << Describe(diagnostics);
  EXPECT_EQ(Serialise(Token(*theme, token).value), R"(["text","system"])");

  selection.token_overrides[token] = R"(["absent","system"])";
  diagnostics.clear();
  EXPECT_EQ(resolver->Resolve(selection, diagnostics), nullptr);
  EXPECT_TRUE(HasRule(diagnostics, "theme.override.value"))
      << Describe(diagnostics);
}

TEST_F(ResolverTest, AnOverrideThatFailsContrastIsRejected) {
  const std::unique_ptr<ThemeResolver> resolver = Create();
  ASSERT_NE(resolver, nullptr);
  Selection selection = Defaults();
  selection.token_overrides = {{"color.text.primary", Quote("#202020")}};
  std::vector<Diagnostic> diagnostics;
  EXPECT_EQ(resolver->Resolve(selection, diagnostics), nullptr);
  EXPECT_TRUE(HasMessage(diagnostics, "theme.contrast.error",
                         "color.text.primary on color.surface.base"));
}

TEST_F(ResolverTest, TheAdrVectorIsRejectedBecauseRec2020FailsOnEveryDevice) {
  overlays_["tokens/accent-amber.tokens.json"] = {
      {"color.text.primary",
       R"({"colorSpace":"oklch","components":[0.76,0.27,220]})"},
      {"color.surface.base", Quote("#484848")},
      {"color.surface.elevated", Quote("#484848")}};
  std::vector<Diagnostic> diagnostics;
  const std::unique_ptr<ThemeResolver> resolver = Create(diagnostics);
  ASSERT_NE(resolver, nullptr) << Describe(diagnostics);
  Selection selection = Defaults();
  selection.options = {"accent=amber"};
  diagnostics.clear();
  EXPECT_EQ(resolver->Resolve(selection, diagnostics), nullptr);
  EXPECT_TRUE(HasMessage(diagnostics, "theme.contrast.error", "4.451:1"))
      << Describe(diagnostics);
  EXPECT_TRUE(HasMessage(diagnostics, "theme.contrast.error", "Rec. 2020"));
  EXPECT_TRUE(HasMessage(diagnostics, "theme.contrast.error", "4.5:1"));
  EXPECT_TRUE(HasMessage(diagnostics, "theme.contrast.error", "accent=amber"));
  EXPECT_TRUE(HasMessage(diagnostics, "theme.contrast.error", "scheme=dark"));
  EXPECT_TRUE(HasMessage(diagnostics, "theme.contrast.warning", "4.556:1"));
  EXPECT_TRUE(HasMessage(diagnostics, "theme.contrast.warning", "4.554:1"));
  EXPECT_FALSE(HasMessage(diagnostics, "theme.contrast.error", "sRGB palette"));
  EXPECT_FALSE(
      HasMessage(diagnostics, "theme.contrast.error", "Display P3 palette"));

  selection.palette = Palette::kSrgb;
  EXPECT_EQ(resolver->Resolve(selection, diagnostics), nullptr);
}

TEST_F(ResolverTest, ContrastBetweenTheLevelsWarnsAndNeverRejects) {
  colours_["color.surface.base"] = Quote("#000000");
  colours_["color.surface.elevated"] = Quote("#000000");
  colours_["color.text.primary"] = Quote("#767676");
  colours_["color.text.secondary"] = Quote("#969696");
  colours_["color.focus.ring"] = Quote("#5b5b5b");
  std::vector<Diagnostic> diagnostics;
  const std::unique_ptr<ThemeResolver> resolver = Create(diagnostics);
  ASSERT_NE(resolver, nullptr) << Describe(diagnostics);
  diagnostics.clear();
  const std::shared_ptr<const ResolvedTheme> theme =
      resolver->Resolve(Defaults(), diagnostics);
  ASSERT_NE(theme, nullptr) << Describe(diagnostics);
  EXPECT_TRUE(HasMessage(diagnostics, "theme.contrast.warning",
                         "color.text.primary on color.surface.base is 4.6"));
  EXPECT_FALSE(HasMessage(diagnostics, "theme.contrast.warning",
                          "color.text.secondary"));
  EXPECT_FALSE(
      HasMessage(diagnostics, "theme.contrast.warning", "color.focus.ring"));
  EXPECT_FALSE(HasErrors(diagnostics)) << Describe(diagnostics);
}

TEST_F(ResolverTest, AFailedLiveChangeKeepsThePreviousSnapshot) {
  overlays_["tokens/accent-amber.tokens.json"] = {
      {"color.text.primary", Quote("#202020")}};
  const std::unique_ptr<ThemeResolver> resolver = Create();
  ASSERT_NE(resolver, nullptr);
  std::vector<Diagnostic> diagnostics;
  ASSERT_TRUE(resolver->Select(Defaults(), diagnostics));
  const std::shared_ptr<const ResolvedTheme> before = resolver->Current();
  Selection broken = Defaults();
  broken.options = {"accent=amber"};
  diagnostics.clear();
  EXPECT_FALSE(resolver->Select(broken, diagnostics));
  EXPECT_TRUE(HasRule(diagnostics, "theme.contrast.error"));
  EXPECT_EQ(resolver->Current(), before);
  EXPECT_EQ(resolver->Current()->options.at("accent"), "blue");
}

TEST_F(ResolverTest, RegistrationChecksTheDefaultTupleInEveryContext) {
  overlays_["tokens/contrast-high.tokens.json"] = {
      {"color.text.primary", Quote("#303030")}};
  std::vector<Diagnostic> diagnostics;
  EXPECT_EQ(Create(diagnostics), nullptr);
  EXPECT_TRUE(HasMessage(diagnostics, "theme.contrast.error", "contrast=high"))
      << Describe(diagnostics);
}

TEST_F(ResolverTest, RegistrationRejectsAThemeThatFailsValidation) {
  ThemeFiles files = Files();
  files["tokens/base.tokens.json"] = "{}";
  std::vector<Diagnostic> diagnostics;
  EXPECT_EQ(ThemeResolver::Create(std::move(files), contract_, diagnostics),
            nullptr);
  EXPECT_TRUE(HasRule(diagnostics, "theme.token.missing"));
}

TEST_F(ResolverTest, LargeTextPairsNeedThreeToOneOnlyAtLargeSizes) {
  contract_.contrast_pairs.push_back(
      ContrastPair{.foreground = "color.accent.played",
                   .background = "color.surface.base",
                   .backdrop = "",
                   .role = "large_text",
                   .font_size = "typography.font_size.display",
                   .font_weight = "typography.font_weight.bold"});
  colours_["color.surface.base"] = Quote("#000000");
  colours_["color.surface.elevated"] = Quote("#000000");
  colours_["color.accent.played"] = Quote("#5b5b5b");
  struct Case {
    std::string size;
    std::string weight;
    bool accepted;
  };
  const std::vector<Case> cases = {
      Case{.size = R"({"value":24,"unit":"px"})",
           .weight = "400",
           .accepted = true},
      Case{.size = R"({"value":1.5,"unit":"rem"})",
           .weight = "400",
           .accepted = true},
      Case{.size = R"({"value":18.66,"unit":"px"})",
           .weight = "700",
           .accepted = true},
      Case{.size = R"({"value":18.6,"unit":"px"})",
           .weight = "700",
           .accepted = false},
      Case{.size = R"({"value":20,"unit":"px"})",
           .weight = "400",
           .accepted = false},
      Case{.size = R"({"value":23.9,"unit":"px"})",
           .weight = "400",
           .accepted = false},
  };
  for (const Case& test : cases) {
    SCOPED_TRACE(test.size + " at " + test.weight);
    colours_["typography.font_size.display"] = test.size;
    colours_["typography.font_weight.bold"] = test.weight;
    std::vector<Diagnostic> diagnostics;
    const std::unique_ptr<ThemeResolver> resolver = Create(diagnostics);
    EXPECT_EQ(resolver != nullptr, test.accepted) << Describe(diagnostics);
    if (!test.accepted) {
      EXPECT_TRUE(HasMessage(diagnostics, "theme.contrast.error",
                             "color.accent.played on color.surface.base"));
    }
  }
}

TEST_F(ResolverTest, ALargeTextPairBelowTheSizeThresholdIsCheckedAsText) {
  contract_.contrast_pairs = {
      ContrastPair{.foreground = "color.text.secondary",
                   .background = "color.surface.base",
                   .backdrop = "",
                   .role = "large_text",
                   .font_size = "typography.font_size.caption",
                   .font_weight = "typography.font_weight.regular"}};
  colours_["color.surface.base"] = Quote("#000000");
  colours_["color.text.secondary"] = Quote("#5b5b5b");
  std::vector<Diagnostic> diagnostics;
  EXPECT_EQ(Create(diagnostics), nullptr);
  EXPECT_TRUE(HasMessage(diagnostics, "theme.contrast.error", "large_text"))
      << Describe(diagnostics);
}

TEST_F(ResolverTest, ATranslucentBackgroundNeedsAnOpaqueBackdrop) {
  contract_.contrast_pairs = {ContrastPair{.foreground = "color.text.primary",
                                           .background = "color.surface.scrim",
                                           .backdrop = "",
                                           .role = "text",
                                           .font_size = "",
                                           .font_weight = ""}};
  colours_["color.surface.scrim"] =
      R"({"colorSpace":"srgb","components":[0,0,0],"alpha":0.5})";
  std::vector<Diagnostic> diagnostics;
  EXPECT_EQ(Create(diagnostics), nullptr);
  EXPECT_TRUE(HasRule(diagnostics, "theme.contrast.backdrop"));

  contract_.contrast_pairs[0].backdrop = "color.surface.base";
  diagnostics.clear();
  EXPECT_NE(Create(diagnostics), nullptr) << Describe(diagnostics);

  colours_["color.surface.base"] = Quote("#ffffff");
  diagnostics.clear();
  EXPECT_EQ(Create(diagnostics), nullptr);
  EXPECT_TRUE(HasMessage(diagnostics, "theme.contrast.error", "over"))
      << Describe(diagnostics);
}

TEST_F(ResolverTest, TextOverMediaMustPassOverAWhitePicture) {
  colours_["color.surface.scrim"] =
      R"({"colorSpace":"srgb","components":[0,0,0],"alpha":0.3})";
  std::vector<Diagnostic> diagnostics;
  EXPECT_EQ(Create(diagnostics), nullptr);
  EXPECT_TRUE(HasMessage(diagnostics, "theme.contrast.error",
                         "color.text.primary on color.surface.scrim over a "
                         "white picture"))
      << Describe(diagnostics);
  EXPECT_FALSE(
      HasMessage(diagnostics, "theme.contrast.error", "over a black picture"))
      << Describe(diagnostics);
}

TEST_F(ResolverTest, TextOverMediaMustPassOverABlackPicture) {
  colours_["color.surface.base"] = Quote("#ffffff");
  colours_["color.surface.elevated"] = Quote("#ffffff");
  colours_["color.text.primary"] = Quote("#101010");
  colours_["color.text.secondary"] = Quote("#202020");
  colours_["color.focus.ring"] = Quote("#1d4ed8");
  colours_["color.surface.scrim"] =
      R"({"colorSpace":"srgb","components":[1,1,1],"alpha":0.3})";
  std::vector<Diagnostic> diagnostics;
  EXPECT_EQ(Create(diagnostics), nullptr);
  EXPECT_TRUE(HasMessage(diagnostics, "theme.contrast.error",
                         "color.text.secondary on color.surface.scrim over a "
                         "black picture"))
      << Describe(diagnostics);
}

TEST_F(ResolverTest, OnlyTheDarkSchemeIsCheckedOverMedia) {
  colours_["color.surface.scrim"] =
      R"({"colorSpace":"srgb","components":[0,0,0],"alpha":0.72})";
  overlays_["tokens/scheme-light.tokens.json"] = {
      {"color.surface.base", Quote("#ffffff")},
      {"color.surface.elevated", Quote("#ffffff")},
      {"color.text.primary", Quote("#101010")},
      {"color.text.secondary", Quote("#303030")},
      {"color.focus.ring", Quote("#1d4ed8")}};
  std::vector<Diagnostic> diagnostics;
  EXPECT_NE(Create(diagnostics), nullptr) << Describe(diagnostics);
  EXPECT_FALSE(HasErrors(diagnostics)) << Describe(diagnostics);
}

TEST_F(ResolverTest, ALightOnlyThemeIsCheckedOverMediaInItsOwnScheme) {
  Edit(manifest_, "set", "/schemes", Parse(R"(["light"])"));
  colours_["color.surface.base"] = Quote("#ffffff");
  colours_["color.surface.elevated"] = Quote("#ffffff");
  colours_["color.text.primary"] = Quote("#101010");
  colours_["color.text.secondary"] = Quote("#303030");
  colours_["color.focus.ring"] = Quote("#1d4ed8");
  colours_["color.surface.scrim"] =
      R"({"colorSpace":"srgb","components":[0,0,0],"alpha":0.72})";
  std::vector<Diagnostic> diagnostics;
  EXPECT_EQ(Create(diagnostics), nullptr);
  EXPECT_TRUE(HasMessage(diagnostics, "theme.contrast.error",
                         "color.text.primary on color.surface.scrim over a "
                         "black picture"))
      << Describe(diagnostics);
}

TEST_F(ResolverTest, ExemptPairsAreNeverChecked) {
  colours_["color.text.disabled"] = Quote("#202020");
  colours_["color.control.disabled"] = Quote("#202020");
  std::vector<Diagnostic> diagnostics;
  EXPECT_NE(Create(diagnostics), nullptr) << Describe(diagnostics);
}

TEST_F(ResolverTest, ShadowTokensCarryOneColourPerLayer) {
  colours_["elevation.panel"] =
      R"([{"color":{"colorSpace":"srgb","components":[0,0,0],"alpha":0.5},)"
      R"("offsetX":{"value":0,"unit":"px"},"offsetY":{"value":2,"unit":"px"},)"
      R"("blur":{"value":4,"unit":"px"},"spread":{"value":0,"unit":"px"}},)"
      R"({"color":"{color.text.primary}",)"
      R"("offsetX":{"value":0,"unit":"px"},"offsetY":{"value":1,"unit":"px"},)"
      R"("blur":{"value":1,"unit":"px"},"spread":{"value":0,"unit":"px"}}])";
  const std::unique_ptr<ThemeResolver> resolver = Create();
  ASSERT_NE(resolver, nullptr);
  std::vector<Diagnostic> diagnostics;
  const std::shared_ptr<const ResolvedTheme> theme =
      resolver->Resolve(Defaults(), diagnostics);
  ASSERT_NE(theme, nullptr) << Describe(diagnostics);
  const ResolvedToken shadow = Token(*theme, "elevation.panel");
  ASSERT_EQ(shadow.colours.size(), 2U);
  EXPECT_EQ(shadow.colours[0].alpha, 0.5);
  EXPECT_EQ(shadow.colours[1], Token(*theme, "color.text.primary").colours[0]);
}

TEST_F(ResolverTest, ReportsAColourThatIsOutOfRange) {
  colours_["color.accent.played"] =
      R"({"colorSpace":"oklch","components":[0.5,2,10]})";
  ThemeFiles files = Files();
  std::vector<Diagnostic> diagnostics;
  EXPECT_EQ(ThemeResolver::Create(std::move(files), contract_, diagnostics),
            nullptr);
  EXPECT_TRUE(HasRule(diagnostics, "theme.colour.invalid") ||
              HasRule(diagnostics, "theme.token.value"))
      << Describe(diagnostics);
}

TEST_F(ResolverTest, ExposesTheLayoutsOfTheManifest) {
  const std::unique_ptr<ThemeResolver> resolver = Create();
  ASSERT_NE(resolver, nullptr);
  const LayoutSet& layouts = resolver->Layouts();
  EXPECT_EQ(layouts.layouts.size(), 2U);
  EXPECT_NE(layouts.Find("hybrid"), nullptr);
  EXPECT_EQ(layouts.defaults.at("mobile"), "hybrid");
}

constexpr std::string_view kRouteControls =
    R"({"airplay":{"tint":"{color.control.foreground}",
    "activeTint":"{color.accent.played}","size":"{target.minimum}"},
    "cast":{"tint":"{color.control.foreground}"}})";

TEST_F(ResolverTest, RouteControlsResolveWhenTheirTintsAreLegible) {
  Edit(manifest_, "set", "/routeControls", Parse(std::string(kRouteControls)));
  colours_["color.accent.played"] = Quote("#80c0ff");
  std::vector<Diagnostic> diagnostics;
  EXPECT_NE(Create(diagnostics), nullptr) << Describe(diagnostics);
}

TEST_F(ResolverTest, ARouteTintBelowThreeToOneIsRejected) {
  Edit(manifest_, "set", "/routeControls", Parse(std::string(kRouteControls)));
  Edit(manifest_, "set", "/routeControls/cast/tint",
       Parse(R"("{color.text.disabled}")"));
  colours_["color.accent.played"] = Quote("#80c0ff");
  colours_["color.text.disabled"] = Quote("#2a2a2a");
  std::vector<Diagnostic> diagnostics;
  EXPECT_EQ(Create(diagnostics), nullptr);
  EXPECT_TRUE(HasMessage(diagnostics, "theme.contrast.error",
                         "routeControls.cast.tint on color.control.background"))
      << Describe(diagnostics);
  EXPECT_TRUE(HasMessage(diagnostics, "theme.contrast.error", "graphic"));
}

TEST_F(ResolverTest, AnActiveRouteTintIsCheckedToo) {
  Edit(manifest_, "set", "/routeControls", Parse(std::string(kRouteControls)));
  colours_["color.accent.played"] = Quote("#2a2a2a");
  std::vector<Diagnostic> diagnostics;
  EXPECT_EQ(Create(diagnostics), nullptr);
  EXPECT_TRUE(HasMessage(diagnostics, "theme.contrast.error",
                         "routeControls.airplay.activeTint"))
      << Describe(diagnostics);
}

TEST_F(ResolverTest, RouteTintsJustAboveThreeToOneAreAccepted) {
  Edit(manifest_, "set", "/routeControls", Parse(std::string(kRouteControls)));
  Edit(manifest_, "set", "/routeControls/cast/tint",
       Parse(R"("{color.text.disabled}")"));
  colours_["color.accent.played"] = Quote("#6a6a6a");
  colours_["color.text.disabled"] = Quote("#6a6a6a");
  std::vector<Diagnostic> diagnostics;
  EXPECT_NE(Create(diagnostics), nullptr) << Describe(diagnostics);
}

TEST_F(ResolverTest, ARouteTintThatIsNotAColourIsRejected) {
  Edit(manifest_, "set", "/routeControls", Parse(std::string(kRouteControls)));
  Edit(manifest_, "set", "/routeControls/cast/tint",
       Parse(R"("{radius.medium}")"));
  colours_["color.accent.played"] = Quote("#80c0ff");
  std::vector<Diagnostic> diagnostics;
  EXPECT_EQ(Create(diagnostics), nullptr);
  EXPECT_TRUE(HasMessage(diagnostics, "theme.route.type", "not a colour"))
      << Describe(diagnostics);
}

TEST_F(ResolverTest, ARouteSizeMustBeAPositiveDimension) {
  Edit(manifest_, "set", "/routeControls", Parse(std::string(kRouteControls)));
  colours_["color.accent.played"] = Quote("#80c0ff");
  Edit(manifest_, "set", "/routeControls/airplay/size",
       Parse(R"("{color.control.foreground}")"));
  std::vector<Diagnostic> diagnostics;
  EXPECT_EQ(Create(diagnostics), nullptr);
  EXPECT_TRUE(HasMessage(diagnostics, "theme.route.type", "positive dimension"))
      << Describe(diagnostics);

  Edit(manifest_, "set", "/routeControls/airplay/size",
       Parse(R"("{target.minimum}")"));
  colours_["target.minimum"] = R"({"value":0,"unit":"px"})";
  diagnostics.clear();
  EXPECT_EQ(Create(diagnostics), nullptr);
  EXPECT_TRUE(HasMessage(diagnostics, "theme.route.type", "positive dimension"))
      << Describe(diagnostics);
}

TEST_F(ResolverTest, ARouteTintThatRefersToAnUnknownTokenIsRejected) {
  Edit(manifest_, "set", "/routeControls", Parse(std::string(kRouteControls)));
  Edit(manifest_, "set", "/routeControls/cast/tint",
       Parse(R"("{color.missing}")"));
  colours_["color.accent.played"] = Quote("#80c0ff");
  std::vector<Diagnostic> diagnostics;
  EXPECT_EQ(Create(diagnostics), nullptr);
  EXPECT_TRUE(HasRule(diagnostics, "theme.token.alias"))
      << Describe(diagnostics);
}

std::string PaintedIcon(std::string_view shape_token,
                        std::string_view stop_token) {
  return absl::StrCat(
      R"(<svg viewBox="0 0 24 24"><defs><linearGradient id="fade">)",
      R"(<stop offset="0" data-token=")", stop_token,
      R"("/></linearGradient></defs><path d="M1 1L5 1L5 5Z" data-token=")",
      shape_token, R"("/></svg>)");
}

size_t CountRule(const std::vector<Diagnostic>& diagnostics,
                 const std::string& rule, const std::string& file,
                 const std::string& member) {
  return static_cast<size_t>(
      std::ranges::count_if(diagnostics, [&](const Diagnostic& diagnostic) {
        return diagnostic.rule == rule && diagnostic.file == file &&
               diagnostic.member == member;
      }));
}

TEST_F(ResolverTest, APaintTokenNamingAColourOfTheContractIsAccepted) {
  colours_["color.accent.played"] = Quote("#80c0ff");
  ThemeFiles files = Files();
  files["icons/play.svg"] =
      PaintedIcon("color.accent.played", "player.seekbar.played");
  std::vector<Diagnostic> diagnostics;
  const std::unique_ptr<ThemeResolver> resolver =
      ThemeResolver::Create(std::move(files), contract_, diagnostics);
  ASSERT_NE(resolver, nullptr) << Describe(diagnostics);
  const std::shared_ptr<const ResolvedTheme> theme =
      resolver->Resolve(Defaults(), diagnostics);
  ASSERT_NE(theme, nullptr) << Describe(diagnostics);
  EXPECT_EQ(Token(*theme, "player.seekbar.played").colours,
            Token(*theme, "color.accent.played").colours);
}

TEST_F(ResolverTest, APaintTokenThatIsNotAColourTokenIsRejected) {
  colours_["color.accent.played"] = Quote("#80c0ff");
  Edit(manifest_, "set", "/decorations/glow", Parse(R"("art/glow.svg")"));
  Edit(manifest_, "set", "/icons/play", Parse(R"("art/arrow.svg")"));
  ThemeFiles files = Files();
  files["art/arrow.svg"] = PaintedIcon("color.accent", "spacing.small");
  files["art/glow.svg"] = PaintedIcon("color.accent.played", "color.base");
  std::vector<Diagnostic> diagnostics;
  EXPECT_EQ(ThemeResolver::Create(std::move(files), contract_, diagnostics),
            nullptr);
  EXPECT_EQ(CountRule(diagnostics, "theme.icon.token", "art/arrow.svg",
                      "color.accent"),
            1U)
      << Describe(diagnostics);
  EXPECT_EQ(CountRule(diagnostics, "theme.icon.token", "art/arrow.svg",
                      "spacing.small"),
            1U)
      << Describe(diagnostics);
  EXPECT_EQ(CountRule(diagnostics, "theme.decoration.token", "art/glow.svg",
                      "color.base"),
            1U)
      << Describe(diagnostics);
  EXPECT_EQ(CountRule(diagnostics, "theme.decoration.token", "art/glow.svg",
                      "color.accent.played"),
            0U)
      << Describe(diagnostics);
}

}
}
