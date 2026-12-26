#include "umbra/theme/compiled.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <map>
#include <memory>
#include <optional>
#include <span>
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
#include "umbra/theme/colour.h"
#include "umbra/theme/compiler.h"
#include "umbra/theme/contexts.h"
#include "umbra/theme/contract.h"
#include "umbra/theme/feed.h"
#include "umbra/theme/layout.h"
#include "umbra/theme/options.h"
#include "umbra/theme/projection.h"
#include "umbra/theme/resolver.h"
#include "umbra/theme/theme_files.h"
#include "umbra/theme/theme_fonts.h"
#include "umbra/theme/video_filter.h"

namespace umbra::theme {
namespace {

using manifest_testing::Edit;
using manifest_testing::FilesFor;
using manifest_testing::Parse;
using manifest_testing::ReadText;
using manifest_testing::Serialise;
using testing_support::Describe;
using testing_support::HasRule;

std::map<std::string, std::string> PassingColours() {
  return {{"color.surface.base", "\"#101010\""},
          {"color.surface.elevated", "\"#1c1c1c\""},
          {"color.text.primary", "\"#ffffff\""},
          {"color.text.secondary", "\"#d0d0d0\""},
          {"color.control.background", "\"#202020\""},
          {"color.control.foreground", "\"#ffffff\""},
          {"color.control.hover", "\"#303030\""},
          {"color.control.pressed", "\"#101010\""},
          {"color.control.disabled", "\"#404040\""},
          {"color.text.disabled", "\"#808080\""},
          {"color.focus.ring", "\"#80c0ff\""}};
}

std::span<const std::uint8_t> Bytes(const std::string& data) {
  return {reinterpret_cast<const std::uint8_t*>(data.data()), data.size()};
}

struct Blob {
  std::string data;

  Blob& Number(std::uint32_t value) {
    for (unsigned shift = 0; shift < 32; shift += 8) {
      data.push_back(static_cast<char>((value >> shift) & 0xFFU));
    }
    return *this;
  }

  Blob& Text(std::string_view text) {
    Number(static_cast<std::uint32_t>(text.size()));
    data.append(text);
    return *this;
  }
};

Blob Header() {
  Blob blob{.data = std::string(kCompiledMagic)};
  blob.Number(kCompiledFormat)
      .Number(kProjectionSchema)
      .Number(kResolvedSectionCount)
      .Text("cat.example.blob");
  return blob;
}

Blob& Option(Blob& blob, std::string_view name,
             std::initializer_list<std::string_view> values,
             std::uint32_t initial) {
  blob.Text(name).Number(static_cast<std::uint32_t>(values.size()));
  for (const std::string_view value : values) {
    blob.Text(value);
  }
  return blob.Number(initial);
}

Blob& Body(Blob& blob) {
  blob.Number(1).Text("{}");
  blob.Number(1).Number(1).Number(0);
  return blob.Number(1).Number(1).Number(0);
}

Blob& Settings(Blob& blob, std::uint32_t combinations) {
  blob.Number(combinations);
  for (std::uint32_t index = 0; index < combinations; ++index) {
    blob.Text("{}");
  }
  return blob;
}

Blob& Axes(Blob& blob, std::uint32_t combinations = 1) {
  return Settings(blob.Number(1).Text("dark").Number(1).Text("desktop"),
                  combinations);
}

Blob& Tables(Blob& blob, std::uint32_t combinations = 1) {
  return Body(Axes(blob, combinations).Number(0).Number(0));
}

Blob& LayoutWithItem(Blob& blob, std::uint32_t kind, std::uint32_t grow) {
  blob.Number(1).Text("bar").Number(1).Text("desktop").Number(0).Text("");
  blob.Number(1).Text("bottom").Text("scrim").Number(1).Number(1);
  return blob.Number(kind).Text("").Number(grow);
}

void Variants(Blob& blob, std::uint32_t count, std::uint32_t text) {
  blob.Number(count);
  for (std::uint32_t index = 0; index < count * kCompiledSectionCount;
       ++index) {
    blob.Number(text);
  }
}

constexpr std::string_view kLighterSchemeTokens =
    R"({"color":{"surface":{"elevated":{"$type":"color","$value":"#2a2a2a"}},)"
    R"("text":{"secondary":{"$type":"color","$value":"#e6e6e6"}}}})";

class CompiledThemeTest : public testing::Test {
 protected:
  void SetUp() override {
    manifest_ = Parse(
        ReadText(absl::StrCat(LUX_THEME_FIXTURES, "/harbour.theme.json")));
  }

  std::map<std::string, std::string> authored_ = PassingColours();

  [[nodiscard]] std::unique_ptr<ThemeResolver> Resolver() {
    std::unique_ptr<ThemeResolver> resolver = ThemeResolver::Create(
        FilesFor(Serialise(manifest_), EmbeddedContract(), authored_),
        EmbeddedContract(), diagnostics_);
    EXPECT_NE(resolver, nullptr) << Describe(diagnostics_);
    return resolver;
  }

  [[nodiscard]] std::string Compiled() {
    const std::unique_ptr<ThemeResolver> resolver = Resolver();
    const std::optional<std::string> compiled =
        resolver == nullptr ? std::nullopt
                            : CompileTheme(*resolver, diagnostics_);
    EXPECT_TRUE(compiled.has_value()) << Describe(diagnostics_);
    return compiled.value_or("");
  }

  [[nodiscard]] std::unique_ptr<ThemeFeed> Open(
      const std::string& data, const std::vector<std::string>& entries,
      Palette palette = Palette::kSrgb) {
    std::optional<CompiledTheme> theme = ReadCompiledTheme(Bytes(data));
    if (!theme.has_value()) {
      ADD_FAILURE() << "the compiled theme cannot be read";
      return nullptr;
    }
    return OpenCompiledTheme(*std::move(theme), entries, palette, diagnostics_);
  }

  base::JsonValue manifest_;
  std::vector<Diagnostic> diagnostics_;
};

TEST_F(CompiledThemeTest, EveryOptionAndPaletteMatchesTheResolver) {
  const std::string data = Compiled();
  const std::unique_ptr<ThemeResolver> resolver = Resolver();
  ASSERT_NE(resolver, nullptr);
  const OptionDeclarations declared = resolver->Options();
  ASSERT_FALSE(declared.empty());
  std::vector<std::vector<std::string>> combinations = {{}};
  for (const auto& [name, option] : declared) {
    std::vector<std::vector<std::string>> next;
    for (const std::vector<std::string>& entries : combinations) {
      for (const std::string& value : option.values) {
        next.push_back(entries);
        next.back().push_back(absl::StrCat(name, "=", value));
      }
    }
    combinations = std::move(next);
  }
  ASSERT_GT(combinations.size(), 1U);
  for (const std::vector<std::string>& entries : combinations) {
    for (const Palette palette : kPalettes) {
      Selection selection;
      selection.options = entries;
      selection.palette = palette;
      const std::shared_ptr<const ResolvedTheme> expected =
          resolver->Resolve(selection, diagnostics_);
      ASSERT_NE(expected, nullptr) << Describe(diagnostics_);
      const std::unique_ptr<ThemeFeed> feed = Open(data, entries, palette);
      ASSERT_NE(feed, nullptr) << Describe(diagnostics_);
      EXPECT_EQ(feed->Bodies(), ProjectTheme(*expected))
          << absl::StrCat(entries.front(), " ", entries.back(), " ",
                          PaletteIdentifier(palette));
      EXPECT_EQ(feed->Settings(), ProjectThemeSettings(*expected))
          << absl::StrCat(entries.front(), " ", entries.back());
    }

    Selection srgb;
    srgb.options = entries;
    const std::shared_ptr<const ResolvedTheme> resolved =
        resolver->Resolve(srgb, diagnostics_);
    ASSERT_NE(resolved, nullptr) << Describe(diagnostics_);
    ThemeColours colours;
    for (const auto& [name, token] : resolved->tokens) {
      if (token.type == "color" && !token.colours.empty()) {
        colours.emplace(name, token.colours.front());
      }
    }
    ASSERT_FALSE(colours.empty());
    const std::unique_ptr<ThemeFeed> wide =
        Open(data, entries, Palette::kRec2020);
    ASSERT_NE(wide, nullptr) << Describe(diagnostics_);
    EXPECT_EQ(wide->SrgbColours(), colours) << entries.front();
    ThemeAmbientFilters filters;
    for (const auto& [name, stack] : resolved->filters) {
      const PortFilterStack port = ToVideoFilterStack(stack, Palette::kSrgb);
      if (!port.blur_radius_px.has_value()) {
        filters.emplace(name, port.filter);
      }
    }
    ASSERT_FALSE(filters.empty());
    EXPECT_EQ(wide->AmbientFilters(), filters) << entries.front();
  }
}

TEST_F(CompiledThemeTest, AnAmbientEffectSurvivesCompilation) {
  Edit(manifest_, "set", "/filters/ambient",
       Parse(R"([{"op":"effect","name":"cat.lux.effect.glow",)"
             R"("parameters":{"spread":2,"amount":0.5},)"
             R"("fallback":[{"op":"blur","radius_percent":6},)"
             R"({"op":"saturate","amount":1.4}]}])"));
  const std::string data = Compiled();
  const std::unique_ptr<ThemeFeed> feed = Open(data, {});
  ASSERT_NE(feed, nullptr) << Describe(diagnostics_);
  const auto ambient = feed->AmbientFilters().find("ambient");
  ASSERT_NE(ambient, feed->AmbientFilters().end());
  EXPECT_FLOAT_EQ(ambient->second.blur_percent, 6.0F);
  EXPECT_EQ(ambient->second.operation_count, 1);
  EXPECT_EQ(ambient->second.effect,
            (penumbra::VideoFilterEffect{
                .name = "cat.lux.effect.glow",
                .parameters = {{.name = "amount", .value = 0.5F},
                               {.name = "spread", .value = 2.0F}}}));

  const std::unique_ptr<ThemeResolver> resolver = Resolver();
  ASSERT_NE(resolver, nullptr);
  const std::shared_ptr<const ResolvedTheme> resolved =
      resolver->Resolve(Selection{}, diagnostics_);
  ASSERT_NE(resolved, nullptr) << Describe(diagnostics_);
  EXPECT_EQ(ToVideoFilterStack(resolved->filters.at("ambient"), Palette::kSrgb)
                .filter,
            ambient->second);
}

TEST_F(CompiledThemeTest, EveryContextMatchesTheResolver) {
  const std::string data = Compiled();
  const std::unique_ptr<ThemeResolver> resolver = Resolver();
  ASSERT_NE(resolver, nullptr);
  const std::unique_ptr<ThemeFeed> feed = Open(data, {"accent=amber"});
  ASSERT_NE(feed, nullptr) << Describe(diagnostics_);
  ASSERT_FALSE(resolver->Schemes().empty());
  ASSERT_FALSE(resolver->Densities().empty());
  for (const std::string& scheme : resolver->Schemes()) {
    for (const std::string& density : resolver->Densities()) {
      for (unsigned flags = 0; flags < 8; ++flags) {
        Selection selection;
        selection.options = {"accent=amber"};
        selection.palette = Palette::kDisplayP3;
        selection.contexts = {.scheme = scheme,
                              .high_contrast = (flags & 1U) != 0,
                              .density = density,
                              .reduced_motion = (flags & 2U) != 0,
                              .hdr = (flags & 4U) != 0};
        const std::shared_ptr<const ResolvedTheme> expected =
            resolver->Resolve(selection, diagnostics_);
        ASSERT_NE(expected, nullptr) << Describe(diagnostics_);
        ASSERT_TRUE(
            feed->Select(selection.palette, selection.contexts, diagnostics_));
        ASSERT_EQ(feed->Bodies(), ProjectTheme(*expected))
            << scheme << " " << density << " " << flags;
      }
    }
  }
}

TEST_F(CompiledThemeTest,
       ALightSelectionCarriesTheSameDarkValuesAsTheResolver) {
  ThemeFiles files =
      FilesFor(Serialise(manifest_), EmbeddedContract(), PassingColours());
  files["tokens/scheme-light.tokens.json"] = kLighterSchemeTokens;
  std::unique_ptr<ThemeResolver> resolver =
      ThemeResolver::Create(std::move(files), EmbeddedContract(), diagnostics_);
  ASSERT_NE(resolver, nullptr) << Describe(diagnostics_);
  const std::optional<std::string> data = CompileTheme(*resolver, diagnostics_);
  ASSERT_TRUE(data.has_value()) << Describe(diagnostics_);
  const std::unique_ptr<ThemeFeed> compiled = Open(*data, {});
  const std::unique_ptr<ThemeFeed> resolved =
      MakeThemeFeed(std::move(resolver), Selection{}, diagnostics_);
  ASSERT_NE(compiled, nullptr) << Describe(diagnostics_);
  ASSERT_NE(resolved, nullptr) << Describe(diagnostics_);

  Contexts light;
  light.scheme = "light";
  for (const Palette palette : kPalettes) {
    ASSERT_TRUE(compiled->Select(palette, light, diagnostics_));
    ASSERT_TRUE(resolved->Select(palette, light, diagnostics_));
    EXPECT_EQ(compiled->Bodies(), resolved->Bodies())
        << PaletteIdentifier(palette);
    EXPECT_TRUE(absl::StrContains(
        compiled->Bodies().at(static_cast<size_t>(ThemeSection::kTokens)),
        R"("media":{)"));
  }
}

TEST_F(CompiledThemeTest, ASchemeItLacksFallsBackAndAnUnknownDensityIsRefused) {
  const std::string data = Compiled();
  const std::unique_ptr<ThemeFeed> feed = Open(data, {});
  ASSERT_NE(feed, nullptr) << Describe(diagnostics_);
  const SectionBodies first = feed->Bodies();
  Contexts contexts = feed->DefaultContexts();
  contexts.scheme = "sepia";
  ASSERT_TRUE(feed->Select(Palette::kSrgb, contexts, diagnostics_));
  EXPECT_EQ(feed->Bodies(), first);
  contexts.density = "watch";
  EXPECT_FALSE(feed->Select(Palette::kSrgb, contexts, diagnostics_));
  EXPECT_TRUE(HasRule(diagnostics_, "theme.context.density"))
      << Describe(diagnostics_);
  EXPECT_EQ(feed->Bodies(), first);
}

TEST_F(CompiledThemeTest, TheLayoutsSurviveCompiling) {
  const std::string data = Compiled();
  const std::unique_ptr<ThemeResolver> resolver = Resolver();
  ASSERT_NE(resolver, nullptr);
  const std::unique_ptr<ThemeFeed> feed = Open(data, {});
  ASSERT_NE(feed, nullptr) << Describe(diagnostics_);
  ASSERT_FALSE(resolver->Layouts().layouts.empty());
  ASSERT_FALSE(resolver->Layouts().defaults.empty());
  for (const auto& [layout_class, name] : resolver->Layouts().defaults) {
    const std::shared_ptr<const ThemeLayout> standard =
        feed->SelectLayout(layout_class, {}, diagnostics_);
    ASSERT_NE(standard, nullptr) << layout_class;
    EXPECT_EQ(standard->name, name);
  }
  for (const ThemeLayout& layout : resolver->Layouts().layouts) {
    ASSERT_FALSE(layout.classes.empty()) << layout.name;
    const std::shared_ptr<const ThemeLayout> compiled =
        feed->SelectLayout(layout.classes.front(), layout.name, diagnostics_);
    ASSERT_NE(compiled, nullptr) << layout.name;
    EXPECT_EQ(*compiled, layout);
  }
}

TEST_F(CompiledThemeTest, ChangingThePaletteKeepsTheChosenOptions) {
  const std::string data = Compiled();
  const std::unique_ptr<ThemeFeed> feed = Open(data, {"accent=amber"});
  const std::unique_ptr<ThemeFeed> expected =
      Open(data, {"accent=amber"}, Palette::kDisplayP3);
  ASSERT_NE(feed, nullptr);
  ASSERT_NE(expected, nullptr);
  EXPECT_NE(feed->Bodies(), expected->Bodies());
  ASSERT_TRUE(
      feed->Select(Palette::kDisplayP3, feed->DefaultContexts(), diagnostics_));
  EXPECT_EQ(feed->Bodies(), expected->Bodies());
}

TEST_F(CompiledThemeTest, BothFeedsKeepTheSrgbPaletteUnderAWiderOne) {
  authored_["color.focus.ring"] =
      R"({"colorSpace":"display-p3","components":[0.2,1,0.2]})";
  Edit(manifest_, "set", "/filters/wash",
       Parse(R"([{"op":"tint","color":"{color.focus.ring}","amount":0.5}])"));
  Selection selection;
  selection.palette = Palette::kDisplayP3;
  const std::shared_ptr<const ResolvedTheme> wide =
      Resolver()->Resolve(selection, diagnostics_);
  ASSERT_NE(wide, nullptr) << Describe(diagnostics_);
  const Rgba authored = wide->tokens.at("color.focus.ring").colours.front();
  ASSERT_LT(ToExtendedSrgb(authored, Palette::kDisplayP3).red, 0.0);

  const std::unique_ptr<ThemeFeed> compiled =
      Open(Compiled(), {}, selection.palette);
  const std::unique_ptr<ThemeFeed> runtime =
      MakeThemeFeed(Resolver(), selection, diagnostics_);
  ASSERT_NE(compiled, nullptr) << Describe(diagnostics_);
  ASSERT_NE(runtime, nullptr) << Describe(diagnostics_);
  ASSERT_TRUE(compiled->AmbientFilters().contains("wash"));

  for (const Palette palette :
       {Palette::kDisplayP3, Palette::kRec2020, Palette::kSrgb}) {
    ASSERT_TRUE(
        compiled->Select(palette, compiled->DefaultContexts(), diagnostics_));
    ASSERT_TRUE(
        runtime->Select(palette, runtime->DefaultContexts(), diagnostics_));
    EXPECT_EQ(runtime->Bodies(), compiled->Bodies())
        << PaletteIdentifier(palette);
    EXPECT_EQ(runtime->SrgbColours(), compiled->SrgbColours())
        << PaletteIdentifier(palette);
    EXPECT_EQ(runtime->AmbientFilters(), compiled->AmbientFilters())
        << PaletteIdentifier(palette);
  }
}

TEST_F(CompiledThemeTest, OptionEntriesAreRefusedAsTheResolverRefusesThem) {
  const std::string data = Compiled();
  const std::array<std::pair<std::vector<std::string>, std::string>, 3> cases =
      {{{{"accent"}, "theme.option.entry"},
        {{"accent=amber", "accent=amber"}, "theme.option.duplicate"},
        {{"accent=purple"}, "theme.option.value"}}};
  for (const auto& [entries, rule] : cases) {
    diagnostics_.clear();
    EXPECT_EQ(Open(data, entries), nullptr) << rule;
    EXPECT_TRUE(HasRule(diagnostics_, rule)) << Describe(diagnostics_);
  }
}

TEST_F(CompiledThemeTest, AnOptionTheThemeDoesNotDeclareIsIgnored) {
  const std::string data = Compiled();
  const std::unique_ptr<ThemeFeed> plain = Open(data, {});
  const std::unique_ptr<ThemeFeed> extra =
      Open(data, {"unknown=anything", "unknown=again"});
  ASSERT_NE(plain, nullptr);
  ASSERT_NE(extra, nullptr) << Describe(diagnostics_);
  EXPECT_EQ(plain->Bodies(), extra->Bodies());
}

TEST_F(CompiledThemeTest, CompilingTwiceGivesTheSameBytesAndSharesTexts) {
  const std::string data = Compiled();
  EXPECT_EQ(data, Compiled());
  const std::optional<CompiledTheme> theme = ReadCompiledTheme(Bytes(data));
  ASSERT_TRUE(theme.has_value());
  EXPECT_LT(theme->bodies.size(),
            theme->variants.size() * kCompiledSectionCount);
  size_t shared = 0;
  for (const std::vector<std::uint32_t>& body : theme->bodies) {
    for (const std::uint32_t chunk : body) {
      shared += theme->chunks.at(chunk).size();
    }
  }
  EXPECT_LT(theme->fragments.size(), shared);
}

TEST_F(CompiledThemeTest, ACompiledThemeHoldsABoundedNumberOfCombinations) {
  for (int index = 0; index < 7; ++index) {
    Edit(manifest_, "set", absl::StrCat("/options/extra", index),
         Parse(R"({"values":["a","b"],"default":"a"})"));
  }
  const std::unique_ptr<ThemeResolver> resolver = Resolver();
  ASSERT_NE(resolver, nullptr);
  EXPECT_FALSE(CompileTheme(*resolver, diagnostics_).has_value());
  EXPECT_TRUE(HasRule(diagnostics_, "theme.compile.options"))
      << Describe(diagnostics_);
}

TEST_F(CompiledThemeTest, EveryTruncationAndAnyTrailingByteIsRejected) {
  const std::string data = Compiled();
  ASSERT_TRUE(ReadCompiledTheme(Bytes(data)).has_value());
  for (size_t length = 0; length < data.size();
       length += length < 512 ? 1 : 97) {
    EXPECT_FALSE(ReadCompiledTheme(Bytes(data.substr(0, length))).has_value())
        << length;
  }
  EXPECT_FALSE(
      ReadCompiledTheme(Bytes(data.substr(0, data.size() - 1))).has_value());
  EXPECT_FALSE(ReadCompiledTheme(Bytes(data + '\0')).has_value());
}

ThemeFonts OneFamily() {
  ThemeFonts fonts;
  fonts.families.push_back(
      ThemeFontFamily{.key = "text",
                      .family = "Example Sans",
                      .licence = "OFL-1.1",
                      .faces = {ThemeFontFace{.file = "fonts/regular.woff2",
                                              .weight_low = 400,
                                              .weight_high = 700,
                                              .italic = false,
                                              .bytes = "face"}}});
  return fonts;
}

TEST_F(CompiledThemeTest, AThemeWithoutFontsPublishesAnEmptyFontSection) {
  const std::unique_ptr<ThemeFeed> feed = Open(Compiled(), {});
  ASSERT_NE(feed, nullptr) << Describe(diagnostics_);
  EXPECT_EQ(feed->Bodies().at(static_cast<size_t>(ThemeSection::kFonts)),
            kNoFonts);
}

TEST_F(CompiledThemeTest, ACompiledThemeCarriesItsFontsAfterTheVariants) {
  const std::unique_ptr<ThemeResolver> resolver = Resolver();
  ASSERT_NE(resolver, nullptr);
  const std::optional<std::string> data =
      CompileTheme(*resolver, diagnostics_, OneFamily());
  ASSERT_TRUE(data.has_value()) << Describe(diagnostics_);
  const std::string plain = Compiled();
  EXPECT_EQ(data->substr(0, plain.size()), plain);
  const std::unique_ptr<ThemeFeed> feed = Open(*data, {});
  ASSERT_NE(feed, nullptr) << Describe(diagnostics_);
  const auto fonts = static_cast<size_t>(ThemeSection::kFonts);
  EXPECT_EQ(feed->Bodies().at(fonts), ProjectFonts(OneFamily()));
  Contexts light;
  light.high_contrast = true;
  ASSERT_TRUE(feed->Select(Palette::kRec2020, light, diagnostics_));
  EXPECT_EQ(feed->Bodies().at(fonts), ProjectFonts(OneFamily()));

  for (size_t length = plain.size() + 1; length < data->size(); ++length) {
    EXPECT_FALSE(ReadCompiledTheme(Bytes(data->substr(0, length))).has_value())
        << length;
  }
  EXPECT_FALSE(ReadCompiledTheme(Bytes(*data + '\0')).has_value());
  EXPECT_FALSE(
      ReadCompiledTheme(Bytes(plain + std::string(4, '\0'))).has_value());
}

TEST_F(CompiledThemeTest, FontsOverTheSectionLimitAreRefused) {
  const std::unique_ptr<ThemeResolver> resolver = Resolver();
  ASSERT_NE(resolver, nullptr);
  ThemeFonts fonts = OneFamily();
  fonts.families.front().faces.front().bytes.assign(kMaxCompiledBodyBytes, 'f');
  EXPECT_FALSE(CompileTheme(*resolver, diagnostics_, fonts).has_value());
  EXPECT_TRUE(HasRule(diagnostics_, "theme.compile.size"))
      << Describe(diagnostics_);
}

TEST(CompiledThemeFormatTest, AWellFormedThemeIsRead) {
  Blob blob = Header();
  blob.Number(1);
  Option(blob, "tone", {"a", "b"}, 1);
  Tables(blob, 2);
  Variants(blob, 48, 0);
  const std::optional<CompiledTheme> theme =
      ReadCompiledTheme(Bytes(blob.data));
  ASSERT_TRUE(theme.has_value());
  EXPECT_EQ(theme->id, "cat.example.blob");
  EXPECT_EQ(theme->options.at("tone").default_value, "b");
  EXPECT_EQ(
      CompiledVariantIndex(*theme, {{"tone", "a"}}, Palette::kRec2020, {}),
      16U);
  EXPECT_EQ(CompiledVariantIndex(
                *theme, {}, Palette::kDisplayP3,
                {.high_contrast = true, .reduced_motion = true, .hdr = true}),
            39U);
  EXPECT_EQ(
      CompiledVariantIndex(*theme, {}, Palette::kSrgb, {.density = "watch"}),
      std::nullopt);
}

TEST(CompiledThemeFormatTest, AnotherMagicFormatSchemaOrSectionCountIsRefused) {
  Blob good = Header();
  good.Number(0);
  Tables(good);
  Variants(good, 24, 0);
  ASSERT_TRUE(ReadCompiledTheme(Bytes(good.data)).has_value());
  for (const size_t at : {0U, 4U, 8U, 12U}) {
    std::string changed = good.data;
    changed.at(at) = static_cast<char>(changed.at(at) + 1);
    EXPECT_FALSE(ReadCompiledTheme(Bytes(changed)).has_value()) << at;
  }
}

TEST(CompiledThemeFormatTest, ABodyMayNotNameAnAbsentPartOrGrowUnbounded) {
  const std::string large((kMaxCompiledBodyBytes / 2) + 1, 'x');
  const auto read = [](std::string_view fragment,
                       std::initializer_list<std::uint32_t> chunk,
                       std::initializer_list<std::uint32_t> body) {
    Blob blob = Header();
    Axes(blob.Number(0)).Number(0).Number(0).Number(1).Text(fragment);
    for (const auto& list : {chunk, body}) {
      blob.Number(1).Number(static_cast<std::uint32_t>(list.size()));
      for (const std::uint32_t entry : list) {
        blob.Number(entry);
      }
    }
    Variants(blob, 24, 0);
    return ReadCompiledTheme(Bytes(blob.data)).has_value();
  };
  EXPECT_TRUE(read(large, {0}, {0}));
  EXPECT_FALSE(read(large, {0, 0}, {0}));
  EXPECT_FALSE(read(large, {0}, {0, 0}));
  EXPECT_FALSE(read("{}", {1}, {0}));
  EXPECT_FALSE(read("{}", {0}, {1}));
  EXPECT_TRUE(read("", {0, 0, 0, 0, 0, 0, 0, 0}, {0}));
  EXPECT_FALSE(read("", {0, 0, 0, 0, 0, 0, 0, 0, 0}, {0}));
}

TEST(CompiledThemeFormatTest, SettingsNeedOneEntryForEachCombination) {
  for (const std::uint32_t entries : {0U, 1U, 3U}) {
    Blob blob = Header();
    blob.Number(1);
    Option(blob, "tone", {"a", "b"}, 0);
    Tables(blob, entries);
    Variants(blob, 48, 0);
    EXPECT_FALSE(ReadCompiledTheme(Bytes(blob.data)).has_value()) << entries;
  }
}

TEST(CompiledThemeFormatTest, AnAxisNeedsBetweenOneAndEightValues) {
  const auto read = [](std::uint32_t schemes) {
    Blob blob = Header();
    blob.Number(0).Number(schemes);
    for (std::uint32_t index = 0; index < schemes; ++index) {
      blob.Text("dark");
    }
    Body(Settings(blob.Number(1).Text("desktop"), 1).Number(0).Number(0));
    Variants(blob, 24 * schemes, 0);
    return ReadCompiledTheme(Bytes(blob.data)).has_value();
  };
  EXPECT_FALSE(read(0));
  EXPECT_TRUE(read(8));
  EXPECT_FALSE(read(9));
}

TEST(CompiledThemeFormatTest, ALayoutIsReadAndItsItemsAreChecked) {
  const auto read = [](std::uint32_t kind, std::uint32_t grow) {
    Blob blob = Header();
    Body(LayoutWithItem(Axes(blob.Number(0)), kind, grow).Number(0));
    Variants(blob, 24, 0);
    return ReadCompiledTheme(Bytes(blob.data)).has_value();
  };
  EXPECT_TRUE(read(static_cast<std::uint32_t>(LayoutItemKind::kSlot), 1));
  EXPECT_FALSE(read(static_cast<std::uint32_t>(LayoutItemKind::kSlot) + 1, 0));
  EXPECT_FALSE(read(0, 2));
}

TEST(CompiledThemeFormatTest, LayoutDefaultsAreSortedAndUnique) {
  Blob blob = Header();
  Axes(blob.Number(0)).Number(0).Number(2);
  blob.Text("desktop").Text("bar").Text("desktop").Text("bar");
  Body(blob);
  Variants(blob, 24, 0);
  EXPECT_FALSE(ReadCompiledTheme(Bytes(blob.data)).has_value());
}

TEST(CompiledThemeFormatTest, InconsistentTablesAreRefused) {
  Blob text_out_of_range = Header();
  text_out_of_range.Number(0);
  Tables(text_out_of_range);
  Variants(text_out_of_range, 24, 1);

  Blob variant_count = Header();
  variant_count.Number(0);
  Tables(variant_count);
  Variants(variant_count, 12, 0);

  Blob initial_out_of_range = Header();
  initial_out_of_range.Number(1);
  Option(initial_out_of_range, "tone", {"a", "b"}, 2);
  Tables(initial_out_of_range, 2);
  Variants(initial_out_of_range, 48, 0);

  Blob unsorted = Header();
  unsorted.Number(2);
  Option(unsorted, "tone", {"a"}, 0);
  Option(unsorted, "dock", {"a"}, 0);
  Tables(unsorted);
  Variants(unsorted, 24, 0);

  Blob too_many_values = Header();
  too_many_values.Number(1).Text("tone").Number(65);
  for (int index = 0; index < 65; ++index) {
    too_many_values.Text("a");
  }
  too_many_values.Number(0);
  Tables(too_many_values);
  Variants(too_many_values, 1560, 0);

  Blob huge_count = Header();
  huge_count.Number(0).Number(0xFFFFFFFFU);

  for (const Blob* blob :
       {&text_out_of_range, &variant_count, &initial_out_of_range, &unsorted,
        &too_many_values, &huge_count}) {
    EXPECT_FALSE(ReadCompiledTheme(Bytes(blob->data)).has_value());
  }
}

}
}
