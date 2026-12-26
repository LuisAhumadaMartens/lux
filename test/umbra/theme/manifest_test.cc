#include "umbra/theme/manifest.h"

#include <algorithm>
#include <cstddef>
#include <initializer_list>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "gtest/gtest.h"
#include "manifest_test_support.h"
#include "theme_test_support.h"
#include "umbra/base/json.h"
#include "umbra/theme/contract.h"
#include "umbra/theme/contract_json.h"
#include "umbra/theme/theme_files.h"

namespace umbra::theme {
namespace {

using manifest_testing::Edit;
using manifest_testing::FilesFor;
using manifest_testing::Parse;
using manifest_testing::ReadText;
using manifest_testing::Serialise;
using testing_support::Describe;
using testing_support::HasRule;

struct EditStep {
  std::string operation;
  std::string pointer;
  std::string value;
};

std::string FixtureText(const std::string& name) {
  return ReadText(absl::StrCat(LUX_THEME_FIXTURES, "/", name, ".theme.json"));
}

std::string Edited(const std::string& fixture,
                   const std::vector<EditStep>& steps) {
  base::JsonValue manifest = Parse(FixtureText(fixture));
  for (const EditStep& step : steps) {
    Edit(manifest, step.operation, step.pointer, Parse(step.value));
  }
  return Serialise(manifest);
}

std::vector<Diagnostic> Validate(const ThemeFiles& files,
                                 const Contract& contract) {
  std::vector<Diagnostic> diagnostics;
  ValidateTheme(files, contract, diagnostics);
  return diagnostics;
}

std::vector<Diagnostic> ValidateManifest(
    const std::string& manifest,
    const std::map<std::string, std::string>& overrides = {},
    std::initializer_list<std::string_view> omit = {}) {
  const Contract& contract = EmbeddedContract();
  return Validate(FilesFor(manifest, contract, overrides, omit), contract);
}

std::vector<Diagnostic> ValidateEdited(const std::string& fixture,
                                       const std::vector<EditStep>& steps) {
  return ValidateManifest(Edited(fixture, steps));
}

const Diagnostic* Find(const std::vector<Diagnostic>& diagnostics,
                       const std::string& rule) {
  for (const Diagnostic& diagnostic : diagnostics) {
    if (diagnostic.rule == rule) {
      return &diagnostic;
    }
  }
  return nullptr;
}

void ExpectRule(const std::vector<Diagnostic>& diagnostics,
                const std::string& rule, const std::string& mention) {
  bool found_rule = false;
  for (const Diagnostic& diagnostic : diagnostics) {
    if (diagnostic.rule != rule) {
      continue;
    }
    found_rule = true;
    if ((diagnostic.member + " " + diagnostic.message).find(mention) !=
        std::string::npos) {
      return;
    }
  }
  ADD_FAILURE() << rule << " naming " << mention
                << (found_rule ? " was not reported\n" : " is absent\n")
                << Describe(diagnostics);
}

TEST(ContractTest, EmbeddedContractParses) {
  const absl::StatusOr<Contract> contract =
      ParseContract(EmbeddedContractJson());
  ASSERT_TRUE(contract.ok()) << contract.status();
  EXPECT_EQ(contract->version, 1);
  EXPECT_EQ(contract->format, 1);
  EXPECT_EQ(contract->semantic_tokens.size(),
            EmbeddedContract().semantic_tokens.size());
  EXPECT_FALSE(contract->semantic_tokens.empty());
  EXPECT_EQ(contract->placeable_controls.size(), 7U);
  EXPECT_TRUE(contract->unplaceable_controls.contains("seek_bar"));
  EXPECT_EQ(contract->filter_operations.size(), 8U);
}

TEST(ContractTest, EmbeddedContractIsTheFileOnDisk) {
  EXPECT_EQ(std::string(EmbeddedContractJson()),
            ReadText(LUX_THEME_CONTRACT_FILE));
}

TEST(ContractTest, RejectsMalformedContracts) {
  EXPECT_FALSE(ParseContract("[]").ok());
  EXPECT_FALSE(ParseContract("{").ok());
  EXPECT_FALSE(ParseContract(R"({"contract":1})").ok());
}

TEST(ContractTest, MemberSettingValuesMatchTheSchema) {
  const base::JsonValue schema = Parse(ReadText(LUX_THEME_SCHEMA));
  const auto& top = std::get<base::JsonValue::Object>(schema.value);
  const auto find = [](const base::JsonValue::Object& object,
                       std::string_view key) -> const base::JsonValue& {
    for (const base::JsonMember& member : object) {
      if (member.key == key) {
        return member.value;
      }
    }
    static const base::JsonValue kNone;
    return kNone;
  };
  const auto& properties =
      std::get<base::JsonValue::Object>(find(top, "properties").value);
  const auto values = [&](std::string_view name) {
    std::vector<std::string> result;
    const auto& property =
        std::get<base::JsonValue::Object>(find(properties, name).value);
    for (const base::JsonValue& item :
         std::get<base::JsonValue::Array>(find(property, "enum").value)) {
      result.push_back(std::get<std::string>(item.value));
    }
    return result;
  };
  EXPECT_EQ(values("fit"),
            (std::vector<std::string>{"contain", "cover", "stretch"}));
  EXPECT_EQ(values("sizing"), (std::vector<std::string>{"fixed", "dynamic"}));
}

class FixtureTest : public testing::TestWithParam<std::string> {};

TEST_P(FixtureTest, ExampleManifestsValidateWithNoErrors) {
  const std::vector<Diagnostic> diagnostics =
      ValidateManifest(FixtureText(GetParam()));
  EXPECT_FALSE(HasErrors(diagnostics)) << Describe(diagnostics);
}

INSTANTIATE_TEST_SUITE_P(Examples, FixtureTest,
                         testing::Values("slate", "thread", "harbour"));

TEST(ManifestTest, ReportsNoErrorsOnTheDefaultOverload) {
  std::vector<Diagnostic> diagnostics;
  const Contract& contract = EmbeddedContract();
  const ThemeFiles files = FilesFor(FixtureText("slate"), contract);
  EXPECT_TRUE(ValidateTheme(files, diagnostics)) << Describe(diagnostics);
}

TEST(ManifestTest, ReportsAMissingManifest) {
  std::vector<Diagnostic> diagnostics;
  EXPECT_FALSE(ValidateTheme(ThemeFiles{}, diagnostics));
  EXPECT_TRUE(HasRule(diagnostics, "theme.manifest.missing"));
}

TEST(ManifestTest, ReportsMalformedJsonAndNonObjects) {
  for (const std::string& text : {std::string("{"), std::string("[]")}) {
    std::vector<Diagnostic> diagnostics;
    EXPECT_FALSE(ValidateTheme(ThemeFiles{{"theme.json", text}}, diagnostics));
    EXPECT_TRUE(HasErrors(diagnostics));
  }
}

TEST(ManifestTest, MissingSemanticTokenNamesTheToken) {
  const std::vector<Diagnostic> diagnostics =
      ValidateManifest(FixtureText("slate"), {}, {"color.focus.ring"});
  ExpectRule(diagnostics, "theme.token.missing", "color.focus.ring");
}

TEST(ManifestTest, SemanticTokenOfTheWrongTypeFails) {
  const std::vector<Diagnostic> diagnostics =
      ValidateManifest(FixtureText("slate"),
                       {{"radius.small", R"({"value":4,"unit":"px"})"},
                        {"color.text.primary", R"({"value":4,"unit":"px"})"}});
  ExpectRule(diagnostics, "theme.token.value", "color.text.primary");
  EXPECT_FALSE(HasRule(diagnostics, "theme.token.missing"));
}

TEST(ManifestTest, TokenValuesAreCheckedAgainstTheirRanges) {
  const std::vector<std::pair<std::string, std::string>> cases = {
      {"opacity.disabled", "1.5"},
      {"layer.controls", "-1"},
      {"radius.small", R"({"value":-2,"unit":"px"})"},
      {"radius.small", R"({"value":2,"unit":"em"})"},
      {"motion.duration.long", R"({"value":2001,"unit":"ms"})"},
      {"motion.duration.long", R"({"value":3,"unit":"s"})"},
      {"motion.easing.standard", "[1.5,0,0,1]"},
      {"motion.easing.standard", "[0,0,1]"},
      {"typography.font_family.ui", "[]"},
      {"typography.font_family.ui", R"(["Helvetica","system"])"},
      {"typography.font_family.ui", R"(["helvetica","system"])"},
      {"typography.font_family.ui", R"(["inherit"])"},
      {"typography.font_family.ui", R"(["system","inherit"])"},
      {"typography.font_family.ui", R"("Helvetica")"},
      {"typography.font_family.ui", R"(["inherit",3,"system"])"},
      {"color.text.primary", R"("not a colour")"},
      {"color.text.primary", R"({"colorSpace":"cmyk","components":[0,0,0]})"},
      {"color.text.primary",
       R"({"colorSpace":"srgb","components":[0,0,0],"alpha":2})"},
      {"elevation.panel", R"({"color":"#000"})"},
  };
  for (const auto& [name, value] : cases) {
    const std::vector<Diagnostic> diagnostics =
        ValidateManifest(FixtureText("slate"), {{name, value}});
    ExpectRule(diagnostics, "theme.token.value", name);
  }
}

TEST(ManifestTest, TokenValuesInsideTheirRangesPass) {
  const std::vector<std::pair<std::string, std::string>> cases = {
      {"opacity.disabled", "1"},
      {"radius.small", R"({"value":0,"unit":"rem"})"},
      {"motion.duration.long", R"({"value":2000,"unit":"ms"})"},
      {"motion.duration.long", R"({"value":2,"unit":"s"})"},
      {"motion.easing.emphasized", "[0.2,0,0,1.4]"},
      {"typography.font_family.ui", R"(["inherit","system"])"},
      {"typography.font_family.ui", R"("system")"},
      {"typography.font_family.ui", R"(["system"])"},
      {"color.text.primary", R"("#ffffff")"},
      {"color.text.primary", R"("{color.text.secondary}")"},
  };
  for (const auto& [name, value] : cases) {
    const std::vector<Diagnostic> diagnostics =
        ValidateManifest(FixtureText("slate"), {{name, value}});
    EXPECT_FALSE(HasErrors(diagnostics)) << name << Describe(diagnostics);
  }
}

TEST(ManifestTest, AliasToAnUnknownTokenFails) {
  const std::vector<Diagnostic> diagnostics = ValidateManifest(
      FixtureText("slate"), {{"color.text.primary", R"("{color.nowhere}")"}});
  ExpectRule(diagnostics, "theme.token.alias", "color.nowhere");
}

TEST(ManifestTest, AliasTakesTheTypeOfItsTarget) {
  const std::vector<Diagnostic> diagnostics = ValidateManifest(
      FixtureText("slate"), {{"color.text.primary", R"("{radius.small}")"}});
  ExpectRule(diagnostics, "theme.token.type", "color.text.primary");
}

TEST(ManifestTest, MissingTokenFileIsReported) {
  const Contract& contract = EmbeddedContract();
  ThemeFiles files = FilesFor(FixtureText("slate"), contract);
  files.erase("tokens/scheme-light.tokens.json");
  const std::vector<Diagnostic> diagnostics = Validate(files, contract);
  ExpectRule(diagnostics, "theme.file.missing", "scheme-light");
}

TEST(ManifestTest, MalformedTokenFileIsReported) {
  const Contract& contract = EmbeddedContract();
  ThemeFiles files = FilesFor(FixtureText("slate"), contract);
  files["tokens/base.tokens.json"] = "{";
  const std::vector<Diagnostic> diagnostics = Validate(files, contract);
  EXPECT_TRUE(HasRule(diagnostics, "theme.token.json"))
      << Describe(diagnostics);
}

TEST(ManifestTest, ContextTokenOfTheWrongTypeIsReported) {
  const Contract& contract = EmbeddedContract();
  ThemeFiles files = FilesFor(FixtureText("slate"), contract);
  files["tokens/scheme-light.tokens.json"] =
      R"({"color":{"text":{"primary":{"$type":"dimension",)"
      R"("$value":{"value":1,"unit":"px"}}}}})";
  const std::vector<Diagnostic> diagnostics = Validate(files, contract);
  ExpectRule(diagnostics, "theme.token.type", "color.text.primary");
  const Diagnostic* found = Find(diagnostics, "theme.token.type");
  ASSERT_NE(found, nullptr);
  EXPECT_EQ(found->file, "tokens/scheme-light.tokens.json");
}

TEST(ManifestTest, UnknownTokenContextIsReported) {
  const std::vector<Diagnostic> diagnostics =
      ValidateEdited("slate", {{"set", "/tokens/contexts/colour",
                                R"({"red":["tokens/red.tokens.json"]})"},
                               {"set", "/tokens/contexts/density/huge",
                                R"(["tokens/huge.tokens.json"])"}});
  ExpectRule(diagnostics, "theme.token.context", "colour");
  ExpectRule(diagnostics, "theme.token.context", "huge");
}

TEST(ManifestTest, MissingRequiredSettingNamesTheSetting) {
  const std::vector<Diagnostic> diagnostics =
      ValidateEdited("slate", {{"remove", "/settings/ui.time.mode", ""}});
  ExpectRule(diagnostics, "theme.settings.required", "ui.time.mode");
}

TEST(ManifestTest, NonThemeableSettingNamesTheKey) {
  std::vector<Diagnostic> diagnostics = ValidateEdited(
      "slate", {{"set", "/settings/network.timeout_ms", "5000"}});
  ExpectRule(diagnostics, "theme.settings.key", "network.timeout_ms");
  diagnostics = ValidateEdited(
      "slate", {{"set", "/settings/ui.theme.signature", R"("abc")"}});
  ExpectRule(diagnostics, "theme.settings.key", "ui.theme.signature");
}

TEST(ManifestTest, MemberSettingsCannotBeRepeatedInSettings) {
  const std::vector<Diagnostic> diagnostics = ValidateEdited(
      "slate", {{"set", "/settings/ui.video.fit", R"("cover")"}});
  ExpectRule(diagnostics, "theme.settings.member", "ui.video.fit");
}

TEST(ManifestTest, SettingValuesAreTyped) {
  const std::vector<std::vector<EditStep>> bad = {
      {{"set", "/settings/ui.video.fill.mode", R"("glow")"}},
      {{"set", "/settings/ui.size.dynamic.follow_ads", R"("true")"}},
      {{"set", "/settings/ui.size.dynamic.min_aspect_ratio", R"("wide")"}},
      {{"set", "/settings/ui.controls.auto_hide_ms", "null"}},
      {{"set", "/fit", R"("fill")"}},
      {{"set", "/sizing", R"("flexible")"}},
      {{"set", "/aspectRatio", R"("0:9")"}},
      {{"set", "/aspectRatio", R"("16:10001")"}},
  };
  for (const std::vector<EditStep>& steps : bad) {
    EXPECT_TRUE(HasRule(ValidateEdited("slate", steps), "theme.settings.value"))
        << steps[0].pointer;
  }
  const std::vector<std::vector<EditStep>> good = {
      {{"set", "/settings/ui.size.dynamic.min_aspect_ratio", R"("")"}},
      {{"set", "/settings/ui.size.dynamic.follow_ads", "true"}},
      {{"set", "/aspectRatio", R"("10000:1")"}},
  };
  for (const std::vector<EditStep>& steps : good) {
    const std::vector<Diagnostic> diagnostics = ValidateEdited("slate", steps);
    EXPECT_FALSE(HasErrors(diagnostics)) << Describe(diagnostics);
  }
}

TEST(ManifestTest, NewerContractFailsAndOlderPasses) {
  const Contract& embedded = EmbeddedContract();
  const std::string manifest =
      Edited("slate", {{"set", "/requires/contract", "2"}});
  ExpectRule(Validate(FilesFor(manifest, embedded), embedded),
             "theme.contract.newer", "contract 2");

  absl::StatusOr<Contract> newer = ParseContract(
      absl::StrReplaceAll(std::string(EmbeddedContractJson()),
                          {{"\"contract\": 1", "\"contract\": 2"}}));
  ASSERT_TRUE(newer.ok());
  ASSERT_EQ(newer->version, 2);
  const std::vector<Diagnostic> accepted =
      Validate(FilesFor(manifest, *newer), *newer);
  EXPECT_FALSE(HasErrors(accepted)) << Describe(accepted);
  const std::vector<Diagnostic> older =
      Validate(FilesFor(FixtureText("slate"), *newer), *newer);
  EXPECT_FALSE(HasErrors(older)) << Describe(older);
}

TEST(ManifestTest, FormatAndIdentityAreChecked) {
  EXPECT_TRUE(HasRule(ValidateEdited("slate", {{"set", "/format", "2"}}),
                      "theme.manifest.format"));
  for (const std::string_view id :
       {"cat.lux", "Cat.lux.slate", "cat.lux.9slate", "cat.lux.sl-ate",
        "cat..slate"}) {
    EXPECT_TRUE(HasRule(
        ValidateEdited("slate", {{"set", "/id", absl::StrCat("\"", id, "\"")}}),
        "theme.manifest.id"))
        << id;
  }
  for (const std::string_view version :
       {"1.0", "01.0.0", "1.0.0+build", "1.0.0-01", "1.0.0-"}) {
    EXPECT_TRUE(HasRule(
        ValidateEdited(
            "slate", {{"set", "/version", absl::StrCat("\"", version, "\"")}}),
        "theme.manifest.version"))
        << version;
  }
  EXPECT_FALSE(HasErrors(
      ValidateEdited("slate", {{"set", "/version", R"("1.0.0-rc.1")"}})));
  EXPECT_TRUE(HasRule(ValidateEdited("slate", {{"set", "/name", R"("")"}}),
                      "theme.manifest.name"));
  EXPECT_TRUE(HasRule(
      ValidateEdited("slate", {{"set", "/schemes", R"(["dark","dark"])"}}),
      "theme.manifest.schemes"));
  EXPECT_TRUE(HasRule(ValidateEdited("slate", {{"remove", "/id", ""}}),
                      "theme.manifest.required"));
  EXPECT_TRUE(HasRule(ValidateEdited("slate", {{"set", "/extra", "1"}}),
                      "theme.manifest.member"));
  EXPECT_TRUE(HasRule(
      ValidateEdited("slate", {{"set", "/requires/contract", R"("1")"}}),
      "theme.contract.requires"));
}

TEST(ManifestTest, OptionsNeedDeclaredValuesAndDefaults) {
  EXPECT_TRUE(
      HasRule(ValidateEdited("harbour",
                             {{"set", "/options/dock/default", R"("loose")"}}),
              "theme.option.default"));
  EXPECT_TRUE(HasRule(ValidateEdited("harbour", {{"set", "/options/dock/values",
                                                  R"(["floating"])"}}),
                      "theme.option.values"));
  EXPECT_TRUE(
      HasRule(ValidateEdited("harbour", {{"set", "/options/dock/values",
                                          R"(["floating","floating"])"}}),
              "theme.option.values"));
  EXPECT_TRUE(HasRule(
      ValidateEdited("harbour", {{"set", "/options/accent/tokens/purple",
                                  R"(["tokens/accent-amber.tokens.json"])"}}),
      "theme.option.overlay"));
  const std::vector<Diagnostic> diagnostics = ValidateEdited(
      "harbour",
      {{"set", "/options/dock/settings/bare/network.timeout_ms", "1"}});
  ExpectRule(diagnostics, "theme.settings.key", "network.timeout_ms");
  EXPECT_FALSE(HasErrors(ValidateEdited(
      "harbour",
      {{"set", "/options/dock/settings/bare/ui.video.fit", R"("cover")"}})));
}

TEST(ManifestTest, OmittedIconsWarnWithoutFailing) {
  const std::vector<Diagnostic> diagnostics =
      ValidateEdited("slate", {{"remove", "/icons/settings", ""}});
  EXPECT_FALSE(HasErrors(diagnostics)) << Describe(diagnostics);
  const Diagnostic* warning = Find(diagnostics, "theme.icon.omitted");
  ASSERT_NE(warning, nullptr);
  EXPECT_EQ(warning->severity, Severity::kWarning);
  EXPECT_EQ(warning->member, "/icons/settings");
  const std::vector<Diagnostic> none =
      ValidateEdited("thread", {{"set", "/icons", "{}"}});
  EXPECT_FALSE(HasErrors(none));
  EXPECT_TRUE(HasRule(none, "theme.icon.omitted", Severity::kWarning));
}

TEST(ManifestTest, IconsMustBeKnownAndPresent) {
  EXPECT_TRUE(HasRule(
      ValidateEdited("slate", {{"set", "/icons/cast", R"("icons/cast.svg")"}}),
      "theme.icon.route"));
  EXPECT_TRUE(HasRule(
      ValidateEdited("slate", {{"set", "/icons/logo", R"("icons/logo.svg")"}}),
      "theme.icon.unknown"));
  EXPECT_TRUE(HasRule(ValidateEdited("slate", {{"set", "/icons/play", "7"}}),
                      "theme.file.reference"));
  const Contract& contract = EmbeddedContract();
  ThemeFiles files = FilesFor(FixtureText("slate"), contract);
  files.erase("icons/play.svg");
  ExpectRule(Validate(files, contract), "theme.file.missing", "/icons/play");
}

TEST(ManifestTest, SurfacesAreChecked) {
  EXPECT_TRUE(HasRule(
      ValidateEdited("slate", {{"set", "/surfaces/band/kind", R"("fog")"}}),
      "theme.surface.kind"));
  EXPECT_TRUE(
      HasRule(ValidateEdited("slate", {{"remove", "/surfaces/band/color", ""}}),
              "theme.surface.colour"));
  EXPECT_TRUE(HasRule(
      ValidateEdited("harbour",
                     {{"set", "/surfaces/dock/filter", R"("missing")"}}),
      "theme.surface.filter"));
  EXPECT_TRUE(HasRule(
      ValidateEdited("slate",
                     {{"set", "/surfaces/band/decoration", R"("missing")"}}),
      "theme.surface.decoration"));
}

TEST(ManifestTest, RouteControlsAreChecked) {
  EXPECT_TRUE(HasRule(
      ValidateEdited("slate", {{"set", "/routeControls/airplay/size", "3"}}),
      "theme.route.property"));
  EXPECT_TRUE(HasRule(
      ValidateEdited("slate", {{"set", "/routeControls/bluetooth", "{}"}}),
      "theme.route.unknown"));
}

TEST(LayoutTest, SlotListedTwiceFails) {
  const std::vector<Diagnostic> diagnostics = ValidateEdited(
      "slate", {{"append", "/layouts/two_row/regions/bottom/rows/1",
                 R"({"item":"slot","slot":"leading"})"}});
  ExpectRule(diagnostics, "theme.layout.placement", "leading");
}

TEST(LayoutTest, MissingOrUnplacedRestSlotFails) {
  EXPECT_TRUE(HasRule(
      ValidateEdited("slate", {{"remove", "/layouts/two_row/rest", ""}}),
      "theme.layout.rest"));
  const std::vector<Diagnostic> diagnostics = ValidateEdited(
      "slate", {{"set", "/layouts/two_row/rest", R"("centre")"}});
  ExpectRule(diagnostics, "theme.layout.placement", "centre");
}

TEST(LayoutTest, DeclaredSlotThatNoRowPlacesFails) {
  const std::vector<Diagnostic> diagnostics = ValidateEdited(
      "slate", {{"set", "/layouts/two_row/slots/centre", R"(["play_pause"])"}});
  ExpectRule(diagnostics, "theme.layout.placement", "centre");
}

TEST(LayoutTest, PlacingSeekBarFails) {
  const std::vector<Diagnostic> diagnostics = ValidateEdited(
      "slate", {{"append", "/layouts/two_row/slots/leading", R"("seek_bar")"}});
  ExpectRule(diagnostics, "theme.layout.unplaceable", "seek_bar");
  for (const std::string_view control : {"skip_ad", "ad_learn_more"}) {
    EXPECT_TRUE(HasRule(
        ValidateEdited("slate", {{"append", "/layouts/two_row/slots/leading",
                                  absl::StrCat("\"", control, "\"")}}),
        "theme.layout.unplaceable"));
  }
}

TEST(LayoutTest, UnknownAndRepeatedControlsFail) {
  EXPECT_TRUE(HasRule(
      ValidateEdited("slate", {{"append", "/layouts/two_row/slots/leading",
                                R"("rewind")"}}),
      "theme.layout.control"));
  EXPECT_TRUE(HasRule(
      ValidateEdited(
          "slate", {{"append", "/layouts/two_row/slots/leading", R"("mute")"}}),
      "theme.layout.control"));
}

TEST(LayoutTest, ProgressIsPlacedAtMostOnce) {
  const std::vector<Diagnostic> diagnostics = ValidateEdited(
      "slate", {{"append", "/layouts/two_row/regions/bottom/rows/1",
                 R"({"item":"progress"})"}});
  EXPECT_TRUE(HasRule(diagnostics, "theme.layout.progress"))
      << Describe(diagnostics);
}

TEST(LayoutTest, AtMostOneGrowingItemPerRow) {
  const std::vector<Diagnostic> twice = ValidateEdited(
      "slate", {{"append", "/layouts/two_row/regions/bottom/rows/0",
                 R"({"item":"spacer","grow":true})"}});
  EXPECT_TRUE(HasRule(twice, "theme.layout.grow")) << Describe(twice);
  EXPECT_TRUE(
      HasRule(ValidateEdited(
                  "slate", {{"set", "/layouts/two_row/regions/bottom/rows/0/0",
                             R"({"item":"title","grow":true})"}}),
              "theme.layout.grow"));
}

TEST(LayoutTest, LimitsAreEnforced) {
  const std::string row =
      R"([{"item":"time_primary"},{"item":"time_primary"},{"item":"time_primary"},)"
      R"({"item":"time_primary"},{"item":"time_primary"},{"item":"time_primary"},)"
      R"({"item":"time_primary"},{"item":"time_primary"},{"item":"time_primary"}])";
  EXPECT_TRUE(HasRule(
      ValidateEdited("slate",
                     {{"set", "/layouts/two_row/regions/bottom/rows/0", row}}),
      "theme.layout.limit"));
  EXPECT_TRUE(HasRule(
      ValidateEdited("slate",
                     {{"set", "/layouts/two_row/regions/bottom/rows", "[]"}}),
      "theme.layout.limit"));
}

TEST(LayoutTest, ShapeErrorsAreReported) {
  EXPECT_TRUE(
      HasRule(ValidateEdited(
                  "slate", {{"set", "/layouts/two_row/classes", R"(["car"])"}}),
              "theme.layout.class"));
  EXPECT_TRUE(
      HasRule(ValidateEdited(
                  "slate", {{"set", "/layouts/two_row/slots/middle", R"([])"}}),
              "theme.layout.slot"));
  EXPECT_TRUE(
      HasRule(ValidateEdited("slate", {{"set", "/layouts/two_row/regions/side",
                                        R"({"rows":[[{"item":"spacer"}]]})"}}),
              "theme.layout.region"));
  EXPECT_TRUE(
      HasRule(ValidateEdited(
                  "slate", {{"set", "/layouts/two_row/regions/bottom/rows/0/0",
                             R"({"item":"logo"})"}}),
              "theme.layout.item"));
  EXPECT_TRUE(
      HasRule(ValidateEdited(
                  "slate", {{"set", "/layouts/two_row/regions/bottom/rows/0/0",
                             R"({"item":"slot"})"}}),
              "theme.layout.slot"));
  EXPECT_TRUE(HasRule(
      ValidateEdited(
          "slate",
          {{"set", "/layouts/two_row/regions/bottom/surface", R"("missing")"}}),
      "theme.layout.surface"));
  EXPECT_TRUE(HasRule(ValidateEdited("slate", {{"set", "/layouts", "{}"}}),
                      "theme.layout.limit"));
}

TEST(LayoutTest, DefaultsCoverEveryServedClass) {
  EXPECT_TRUE(
      HasRule(ValidateEdited("slate", {{"remove", "/layoutDefaults/tv", ""}}),
              "theme.layout.defaults"));
  EXPECT_TRUE(HasRule(
      ValidateEdited("slate", {{"set", "/layoutDefaults/tv", R"("two_row")"}}),
      "theme.layout.defaults"));
  EXPECT_TRUE(HasRule(
      ValidateEdited("slate", {{"set", "/layoutDefaults/tv", R"("missing")"}}),
      "theme.layout.defaults"));
  EXPECT_TRUE(HasRule(
      ValidateEdited("slate", {{"set", "/layoutDefaults/car", R"("two_row")"}}),
      "theme.layout.defaults"));
}

std::string Stack(const std::string& operations) {
  return absl::StrCat("[", operations, "]");
}

std::vector<Diagnostic> ValidateStack(const std::string& stack) {
  return ValidateEdited(
      "slate", {{"set", "/filters", absl::StrCat("{\"test\":", stack, "}")}});
}

TEST(FilterTest, AcceptsTheGrammarLimits) {
  const std::string head = R"({"op":"blur","radius_px":64})";
  std::string eight = head;
  for (int index = 0; index < 7; ++index) {
    eight += R"(,{"op":"noise","amount":0.2})";
  }
  EXPECT_FALSE(HasErrors(ValidateStack(Stack(eight))));
  EXPECT_FALSE(HasErrors(ValidateStack(Stack(
      R"({"op":"effect","name":"cat.lux.effect.refraction",)"
      R"("parameters":{"strength":0.5},)"
      R"("fallback":[{"op":"blur","radius_px":24},)"
      R"({"op":"tint","color":"{color.surface.scrim}","amount":0.5}]})"))));
}

TEST(FilterTest, RejectsASecondBlur) {
  const std::vector<Diagnostic> diagnostics = ValidateStack(
      Stack(R"({"op":"blur","radius_px":4},{"op":"blur","radius_px":4})"));
  EXPECT_TRUE(HasRule(diagnostics, "theme.filter.blur.position"))
      << Describe(diagnostics);
  EXPECT_TRUE(HasRule(
      ValidateStack(
          Stack(R"({"op":"tint","color":"{color.surface.scrim}","amount":1},)"
                R"({"op":"blur","radius_px":4})")),
      "theme.filter.blur.position"));
}

TEST(FilterTest, RejectsNineOperations) {
  std::string nine = R"({"op":"blur","radius_px":4})";
  for (int index = 0; index < 8; ++index) {
    nine += R"(,{"op":"vignette","amount":0.1})";
  }
  EXPECT_TRUE(HasRule(ValidateStack(Stack(nine)), "theme.filter.length"));
  EXPECT_TRUE(HasRule(ValidateStack("[]"), "theme.filter.length"));
}

TEST(FilterTest, RejectsABlurWithTwoUnits) {
  EXPECT_TRUE(HasRule(
      ValidateStack(Stack(R"({"op":"blur","radius_px":4,"radius_percent":5})")),
      "theme.filter.blur.unit"));
  EXPECT_TRUE(HasRule(ValidateStack(Stack(R"({"op":"blur"})")),
                      "theme.filter.blur.unit"));
}

TEST(FilterTest, RejectsASiblingOfAnEffect) {
  const std::string effect =
      R"({"op":"effect","name":"cat.lux.effect.refraction",)"
      R"("fallback":[{"op":"saturate","amount":1}]})";
  EXPECT_TRUE(HasRule(ValidateStack(Stack(absl::StrCat(
                          effect, R"(,{"op":"opacity","amount":1})"))),
                      "theme.filter.effect.stack"));
  EXPECT_TRUE(HasRule(ValidateStack(Stack(absl::StrCat(effect, ",", effect))),
                      "theme.filter.effect.stack"));
}

TEST(FilterTest, RejectsANestedEffect) {
  EXPECT_TRUE(HasRule(
      ValidateStack(
          Stack(R"({"op":"effect","name":"cat.lux.effect.refraction",)"
                R"("fallback":[{"op":"effect","name":"cat.lux.effect.inner",)"
                R"("fallback":[{"op":"saturate","amount":1}]}]})")),
      "theme.filter.effect.nested"));
}

TEST(FilterTest, EffectNeedsAValidFallbackAndName) {
  EXPECT_TRUE(HasRule(
      ValidateStack(Stack(R"({"op":"effect","name":"cat.lux.effect.x"})")),
      "theme.filter.effect.fallback"));
  EXPECT_TRUE(HasRule(
      ValidateStack(
          Stack(R"({"op":"effect","name":"cat.lux.effect.x","fallback":[]})")),
      "theme.filter.effect.fallback"));
  EXPECT_TRUE(HasRule(
      ValidateStack(Stack(
          R"({"op":"effect","name":"Effect","fallback":[{"op":"noise","amount":0}]})")),
      "theme.filter.effect.name"));
  EXPECT_TRUE(HasRule(
      ValidateStack(Stack(
          R"({"op":"effect","name":"cat.lux.effect.x","parameters":{"A":1},)"
          R"("fallback":[{"op":"noise","amount":0}]})")),
      "theme.filter.effect.parameters"));
  EXPECT_TRUE(
      HasRule(ValidateStack(
                  Stack(R"({"op":"effect","name":"cat.lux.effect.x","extra":1,)"
                        R"("fallback":[{"op":"noise","amount":0}]})")),
              "theme.filter.member"));
}

TEST(FilterTest, ParametersStayInRange) {
  for (const std::string_view operation :
       {R"({"op":"blur","radius_px":65})",
        R"({"op":"blur","radius_percent":26})",
        R"({"op":"blur","radius_px":-1})",
        R"({"op":"blur","radius_px":4},{"op":"brightness","amount":2.1})",
        R"({"op":"saturate","amount":3.1})", R"({"op":"noise","amount":0.21})",
        R"({"op":"opacity","amount":1.1})",
        R"({"op":"vignette","amount":"x"})"}) {
    EXPECT_TRUE(HasRule(ValidateStack(Stack(std::string(operation))),
                        "theme.filter.range"))
        << operation;
  }
  EXPECT_TRUE(HasRule(ValidateStack(Stack(R"({"op":"sepia","amount":1})")),
                      "theme.filter.operation"));
  EXPECT_TRUE(
      HasRule(ValidateStack(Stack(R"({"op":"tint","color":7,"amount":1})")),
              "theme.filter.colour"));
  EXPECT_TRUE(HasRule(ValidateStack(Stack(R"({"op":"noise"})")),
                      "theme.filter.parameter"));
  EXPECT_TRUE(
      HasRule(ValidateStack(Stack(R"({"op":"noise","amount":0,"extra":1})")),
              "theme.filter.member"));
}

TEST(FilterTest, AmbientFillNeedsAnExistingPercentageStack) {
  EXPECT_TRUE(HasRule(
      ValidateEdited(
          "slate", {{"set", "/settings/ui.video.fill.filter", R"("missing")"}}),
      "theme.filter.unknown"));
  EXPECT_TRUE(HasRule(
      ValidateEdited("harbour",
                     {{"set", "/settings/ui.video.fill.filter", R"("frost")"}}),
      "theme.filter.ambient"));
  EXPECT_FALSE(HasErrors(ValidateEdited(
      "harbour", {{"set", "/settings/ui.video.fill.filter", R"("ambient")"}})));
  EXPECT_TRUE(
      HasRule(ValidateEdited(
                  "harbour",
                  {{"set", "/options/dock/settings/bare/ui.video.fill.filter",
                    R"("frost")"}}),
              "theme.filter.ambient"));
}

TEST(FilterTest, HarboursGlassStacksPassForGlassAndFailForAmbientFill) {
  EXPECT_FALSE(HasErrors(ValidateEdited("harbour", {})));
  for (const std::string_view stack : {"frost", "frost_refracted"}) {
    SCOPED_TRACE(stack);
    const std::string quoted = '"' + std::string(stack) + '"';
    EXPECT_FALSE(HasErrors(
        ValidateEdited("harbour", {{"set", "/surfaces/dock/filter", quoted}})));
    EXPECT_TRUE(HasRule(
        ValidateEdited("harbour",
                       {{"set", "/settings/ui.video.fill.filter", quoted}}),
        "theme.filter.ambient"));
  }
}

TEST(FilterTest, StackNamesAndCountAreLimited) {
  EXPECT_TRUE(HasRule(
      ValidateEdited("slate", {{"set", "/filters",
                                R"({"Bad":[{"op":"noise","amount":0}]})"}}),
      "theme.filter.name"));
  EXPECT_TRUE(HasRule(ValidateEdited("slate", {{"set", "/filters", "[]"}}),
                      "theme.manifest.type"));
  EXPECT_TRUE(
      HasRule(ValidateEdited("slate", {{"set", "/filters", R"({"x":{}})"}}),
              "theme.filter.stack"));
}

class CaseTest : public testing::Test {
 protected:
  static std::vector<Diagnostic> Run(const base::JsonValue& test_case) {
    const auto& fields = std::get<base::JsonValue::Object>(test_case.value);
    const auto field = [&](std::string_view name) -> const base::JsonValue& {
      for (const base::JsonMember& member : fields) {
        if (member.key == name) {
          return member.value;
        }
      }
      static const base::JsonValue kNone;
      return kNone;
    };
    base::JsonValue manifest =
        Parse(FixtureText(std::get<std::string>(field("fixture").value)));
    for (const base::JsonValue& edit :
         std::get<base::JsonValue::Array>(field("edits").value)) {
      const auto& parts = std::get<base::JsonValue::Array>(edit.value);
      Edit(manifest, std::get<std::string>(parts[0].value),
           std::get<std::string>(parts[1].value),
           parts.size() > 2 ? parts[2] : base::JsonValue{});
    }
    return ValidateManifest(Serialise(manifest));
  }
};

TEST_F(CaseTest, EverySchemaCaseThatIsValidPassesTheValidator) {
  const base::JsonValue cases = Parse(ReadText(LUX_THEME_CASES));
  size_t valid = 0;
  for (const base::JsonValue& test_case :
       std::get<base::JsonValue::Array>(cases.value)) {
    const auto& fields = std::get<base::JsonValue::Object>(test_case.value);
    std::string name;
    std::string expect;
    for (const base::JsonMember& member : fields) {
      if (member.key == "name") {
        name = std::get<std::string>(member.value.value);
      } else if (member.key == "expect") {
        expect = std::get<std::string>(member.value.value);
      }
    }
    if (expect != "valid") {
      continue;
    }
    ++valid;
    const std::vector<Diagnostic> diagnostics = Run(test_case);
    if (name == "layout with twelve layouts") {
      EXPECT_TRUE(HasRule(diagnostics, "theme.layout.placement"));
      continue;
    }
    if (name == "no icons section" || name == "empty icons section") {
      EXPECT_TRUE(HasRule(diagnostics, "theme.animation.target"));
      EXPECT_TRUE(HasRule(diagnostics, "theme.animation.topology"));
      continue;
    }
    if (name == "track with sixteen keyframes") {
      EXPECT_TRUE(HasRule(diagnostics, "theme.animation.rest"));
      continue;
    }
    EXPECT_FALSE(HasErrors(diagnostics)) << name << "\n"
                                         << Describe(diagnostics);
  }
  EXPECT_GE(valid, 40U);
}

TEST_F(CaseTest, SchemaCasesAboutTheCheckedRulesAreRejected) {
  const std::vector<std::string> names = {
      "missing id",
      "version with build metadata",
      "missing required setting",
      "ambient filter naming an unknown stack",
      "layout default naming a layout that omits the class",
      "layout with an unknown rest slot",
      "layout with an unknown item",
      "slot item without a slot",
      "token modifier outside the contract",
      "cast as an icon",
      "two effects",
      "noise over its bound",
  };
  const base::JsonValue cases = Parse(ReadText(LUX_THEME_CASES));
  std::vector<std::string> remaining = names;
  for (const base::JsonValue& test_case :
       std::get<base::JsonValue::Array>(cases.value)) {
    const auto& fields = std::get<base::JsonValue::Object>(test_case.value);
    std::string name;
    for (const base::JsonMember& member : fields) {
      if (member.key == "name") {
        name = std::get<std::string>(member.value.value);
      }
    }
    const auto found = std::ranges::find(remaining, name);
    if (found == remaining.end()) {
      continue;
    }
    remaining.erase(found);
    const std::vector<Diagnostic> diagnostics = Run(test_case);
    EXPECT_TRUE(HasErrors(diagnostics)) << name;
  }
  EXPECT_TRUE(remaining.empty());
}

TEST_F(CaseTest, EveryInvalidAnimationCaseIsRejected) {
  const base::JsonValue cases = Parse(ReadText(LUX_THEME_CASES));
  size_t checked = 0;
  for (const base::JsonValue& test_case :
       std::get<base::JsonValue::Array>(cases.value)) {
    const auto& fields = std::get<base::JsonValue::Object>(test_case.value);
    std::string name;
    std::string expect;
    bool animated = false;
    for (const base::JsonMember& member : fields) {
      if (member.key == "name") {
        name = std::get<std::string>(member.value.value);
      } else if (member.key == "expect") {
        expect = std::get<std::string>(member.value.value);
      } else if (member.key == "edits") {
        for (const base::JsonValue& edit :
             std::get<base::JsonValue::Array>(member.value.value)) {
          const auto& parts = std::get<base::JsonValue::Array>(edit.value);
          animated =
              animated ||
              std::get<std::string>(parts[1].value).starts_with("/animations");
        }
      }
    }
    if (expect != "invalid" || !animated) {
      continue;
    }
    ++checked;
    EXPECT_TRUE(HasErrors(Run(test_case))) << name;
  }
  EXPECT_GE(checked, 30U);
}

}
}
