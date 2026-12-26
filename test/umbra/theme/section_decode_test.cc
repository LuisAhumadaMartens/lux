#include "umbra/theme/section_decode.h"

#include <cstddef>
#include <cstdint>
#include <fstream>
#include <ios>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "gtest/gtest.h"
#include "umbra/theme/animation.h"
#include "umbra/theme/colour.h"
#include "umbra/theme/compiled.h"
#include "umbra/theme/contexts.h"
#include "umbra/theme/feed.h"
#include "umbra/theme/resolver.h"
#include "umbra/theme/svg_icon.h"
#include "umbra/theme/theme_files.h"

namespace umbra::theme {
namespace {

TEST(SectionDecodeTest, ReadsTheTokensOfEachType) {
  const auto tokens = DecodeTokensSection(
      R"({"palette":"srgb","tokens":{)"
      R"("a":{"type":"color","value":{"space":"srgb","red":0.5,"green":0,)"
      R"("blue":1,"alpha":0.25}},)"
      R"("b":{"type":"dimension","value":12},)"
      R"("c":{"type":"shadow","value":[{"color":{"space":"srgb","red":0,)"
      R"("green":0,"blue":0,"alpha":1}}]}}})");
  ASSERT_TRUE(tokens.ok()) << tokens.status();
  ASSERT_EQ(tokens->size(), 3U);
  ASSERT_EQ(tokens->at("a").colours.size(), 1U);
  EXPECT_DOUBLE_EQ(tokens->at("a").colours.front().red, 0.5);
  EXPECT_DOUBLE_EQ(tokens->at("a").colours.front().alpha, 0.25);
  EXPECT_EQ(tokens->at("b").type, "dimension");
  EXPECT_TRUE(tokens->at("b").colours.empty());
  EXPECT_EQ(tokens->at("c").colours.size(), 1U);
}

TEST(SectionDecodeTest, ReadsSurfacesAndTheirFilterStacks) {
  const auto set = DecodeSurfacesSection(
      R"({"surfaces":{)"
      R"("band":{"kind":"scrim","color":{"space":"srgb","red":0,)"
      R"("green":0,"blue":0,"alpha":0.5}},)"
      R"("dock":{"kind":"glass","filter":"frost",)"
      R"("tint":{"space":"srgb","red":1,"green":0,"blue":0,"alpha":1},)"
      R"("fallback":{"space":"srgb","red":0,"green":1,"blue":0,"alpha":1}},)"
      R"("bare":{"kind":"none"}},)"
      R"("filters":{"frost":{"operations":[)"
      R"({"op":"blur","radius_px":24},{"op":"saturate","amount":1.5}]}}})");
  ASSERT_TRUE(set.ok()) << set.status();
  EXPECT_EQ(set->surfaces.at("band").kind, SurfaceKind::kScrim);
  ASSERT_TRUE(set->surfaces.at("band").colour.has_value());
  EXPECT_DOUBLE_EQ(set->surfaces.at("band").colour->alpha, 0.5);
  EXPECT_EQ(set->surfaces.at("dock").kind, SurfaceKind::kGlass);
  EXPECT_EQ(set->surfaces.at("dock").filter, "frost");
  EXPECT_TRUE(set->surfaces.at("dock").tint.has_value());
  EXPECT_TRUE(set->surfaces.at("dock").fallback.has_value());
  EXPECT_EQ(set->surfaces.at("bare").kind, SurfaceKind::kNone);
  ASSERT_EQ(set->filters.at("frost").operations.size(), 2U);
  EXPECT_EQ(set->filters.at("frost").operations.at(0).op, "blur");
  EXPECT_EQ(
      set->filters.at("frost").operations.at(0).parameters.at("radius_px"), 24);
  EXPECT_EQ(set->filters.at("frost").operations.at(1).op, "saturate");
}

TEST(SectionDecodeTest, RejectsMalformedSurfaces) {
  for (const std::string_view body :
       {std::string_view("["), std::string_view(R"({"surfaces":{}})"),
        std::string_view(R"({"filters":{}})"),
        std::string_view(R"({"surfaces":{"a":{}},"filters":{}})"),
        std::string_view(R"({"surfaces":{},"filters":{"a":{}}})"),
        std::string_view(
            R"({"surfaces":{},"filters":{"a":{"operations":[1]}}})")}) {
    EXPECT_FALSE(DecodeSurfacesSection(body).ok()) << body;
  }
}

TEST(SectionDecodeTest, ReadsAnIconWithItsCommands) {
  const auto icons = DecodeIconsSection(
      R"({"icons":{"play":{"view_box":[0,0,24,24],"nodes":[)"
      R"({"element":"svg","parent":null,"attributes":{},"commands":[]},)"
      R"({"element":"path","parent":0,"attributes":{"fill":"currentColor"},)"
      R"("commands":[["M",1,2],["L",3,4],["C",1,2,3,4,5,6],["Z"]]}]}}})");
  ASSERT_TRUE(icons.ok()) << icons.status();
  const SvgIcon& play = icons->at("play");
  ASSERT_EQ(play.nodes.size(), 2U);
  EXPECT_EQ(play.nodes[1].parent, 0U);
  EXPECT_EQ(play.nodes[1].attributes.at("fill"), "currentColor");
  ASSERT_EQ(play.nodes[1].commands.size(), 4U);
  EXPECT_EQ(play.nodes[1].commands[2].op, SvgOp::kCubic);
  EXPECT_DOUBLE_EQ(play.nodes[1].commands[2].control2.y, 4);
  EXPECT_DOUBLE_EQ(play.nodes[1].commands[2].end.x, 5);
}

TEST(SectionDecodeTest, ReadsTheThemeIdentifier) {
  const auto id = DecodeThemeId(R"({"theme":"cat.example"})");
  ASSERT_TRUE(id.ok()) << id.status();
  EXPECT_EQ(*id, "cat.example");
}

TEST(SectionDecodeTest, RefusesMalformedSections) {
  for (const std::string_view body :
       {std::string_view(""), std::string_view("[]"), std::string_view("{}"),
        std::string_view(R"({"tokens":{"a":1}})"),
        std::string_view(R"({"tokens":{"a":{"type":"color"}}})"),
        std::string_view(
            R"({"tokens":{"a":{"type":"shadow","value":[1]}}})")}) {
    EXPECT_FALSE(DecodeTokensSection(body).ok()) << body;
    EXPECT_FALSE(DecodeThemeId(body).ok()) << body;
  }
  const std::string node = R"({"icons":{"a":{"view_box":[0,0,1,1],"nodes":[)";
  for (const std::string_view bad :
       {std::string_view(
            R"({"element":"svg","parent":0,"attributes":{},"commands":[]})"),
        std::string_view(R"({"element":"svg","parent":null,"attributes":{},)"
                         R"("commands":[["M",1]]})"),
        std::string_view(R"({"element":"svg","parent":null,"attributes":{},)"
                         R"("commands":[["Q",1,2]]})"),
        std::string_view(R"({"element":"svg","parent":null,)"
                         R"("attributes":{"fill":1},"commands":[]})")}) {
    EXPECT_FALSE(DecodeIconsSection(node + std::string(bad) + "]}}}").ok())
        << bad;
  }
  EXPECT_FALSE(
      DecodeIconsSection(R"({"icons":{"a":{"view_box":[0,0,1],"nodes":[]}}})")
          .ok());
}

std::string AnimationBody(const std::string& timing, const std::string& track) {
  return R"({"animations":{"seek":{"loop":false,"alternate":false,)" + timing +
         R"(,"tracks":[)" + track + "]}}}";
}

std::string TrackBody(const std::string& property, const std::string& value,
                      const std::string& easing = R"({"kind":"linear"})",
                      const std::string& stagger = "0") {
  return R"({"target":"icon","property":")" + property +
         R"(","origin":[0.5,1],"stop":0,"stagger_ms":)" + stagger +
         R"(,"keyframes":[{"offset":0,"easing":)" + easing + R"(,"value":)" +
         value + "}]}";
}

constexpr const char* kTiming = R"("duration_ms":200,"delay_ms":20)";

TEST(SectionDecodeTest, ReadsAnAnimationWithEveryKindOfValue) {
  const auto animations = DecodeAnimationsSection(AnimationBody(
      kTiming, TrackBody("translate", "[1,2]",
                         R"({"kind":"curve","curve":[0.1,0.2,0.3,0.4]})") +
                   "," +
                   TrackBody("opacity", "0.5",
                             R"({"kind":"samples","samples":[0,0.5,1]})") +
                   "," + TrackBody("path", R"("play")")));
  ASSERT_TRUE(animations.ok()) << animations.status();
  const ResolvedAnimation& seek = animations->at("seek");
  EXPECT_EQ(seek.duration_ms, 200);
  EXPECT_EQ(seek.delay_ms, 20);
  ASSERT_EQ(seek.tracks.size(), 3U);
  EXPECT_DOUBLE_EQ(seek.tracks[0].origin[1], 1);
  EXPECT_DOUBLE_EQ(seek.tracks[0].keyframes[0].numbers[1], 2);
  EXPECT_EQ(seek.tracks[0].keyframes[0].easing.kind, EasingKind::kCurve);
  EXPECT_EQ(seek.tracks[1].keyframes[0].easing.samples.size(), 3U);
  EXPECT_EQ(seek.tracks[2].keyframes[0].source, "play");
}

TEST(SectionDecodeTest, RefusesAnAnimationOutsideItsLimits) {
  const std::string track = TrackBody("opacity", "1");
  for (const char* timing :
       {R"("duration_ms":0,"delay_ms":0)",
        R"("duration_ms":10001,"delay_ms":0)",
        R"("duration_ms":200,"delay_ms":-1)",
        R"("duration_ms":200,"delay_ms":1001)", R"("duration_ms":200)"}) {
    EXPECT_FALSE(DecodeAnimationsSection(AnimationBody(timing, track)).ok())
        << timing;
  }
  for (const std::string& bad :
       {TrackBody("opacity", "1", R"({"kind":"linear"})", "201"),
        TrackBody("opacity", "1", R"({"kind":"linear"})", "-1"),
        TrackBody("opacity", "[1,2]"), TrackBody("translate", "1"),
        TrackBody("path", "1"), TrackBody("fill", "1"),
        TrackBody("wobble", "1"),
        TrackBody("opacity", "1", R"({"kind":"spring"})"),
        TrackBody("opacity", "1", R"({"kind":"samples","samples":[1]})"),
        TrackBody("opacity", "1", R"({"kind":"curve","curve":[1]})")}) {
    EXPECT_FALSE(DecodeAnimationsSection(AnimationBody(kTiming, bad)).ok())
        << bad;
  }
  EXPECT_FALSE(DecodeAnimationsSection("{}").ok());
  EXPECT_FALSE(DecodeDecorationsSection("{}").ok());
}

TEST(SectionDecodeTest, EveryOfficialThemeDecodesInEveryContext) {
  for (const std::string name : {"classic", "edge", "inline"}) {
    std::ifstream file(std::string(LUX_OFFICIAL_THEMES) + "/" + name + ".luxc",
                       std::ios::binary);
    const std::vector<std::uint8_t> bytes(
        (std::istreambuf_iterator<char>(file)),
        std::istreambuf_iterator<char>());
    std::optional<CompiledTheme> compiled = ReadCompiledTheme(bytes);
    ASSERT_TRUE(compiled.has_value()) << name;
    const std::string expected(compiled->id);
    std::vector<Diagnostic> diagnostics;
    const std::unique_ptr<ThemeFeed> feed = OpenCompiledTheme(
        *std::move(compiled), {}, Palette::kSrgb, diagnostics);
    ASSERT_NE(feed, nullptr) << name;
    const auto body = [&feed](ThemeSection section) -> const std::string& {
      return feed->Bodies().at(static_cast<size_t>(section));
    };
    for (const bool high : {false, true}) {
      Contexts contexts = feed->DefaultContexts();
      contexts.high_contrast = high;
      contexts.reduced_motion = high;
      ASSERT_TRUE(feed->Select(Palette::kSrgb, contexts, diagnostics));
      const auto tokens = DecodeTokensSection(body(ThemeSection::kTokens));
      ASSERT_TRUE(tokens.ok()) << name << " " << tokens.status();
      EXPECT_FALSE(tokens->empty());
      const auto icons = DecodeIconsSection(body(ThemeSection::kIcons));
      ASSERT_TRUE(icons.ok()) << name << " " << icons.status();
      EXPECT_FALSE(icons->empty());
      const auto decorations =
          DecodeDecorationsSection(body(ThemeSection::kIcons));
      ASSERT_TRUE(decorations.ok()) << name << " " << decorations.status();
      const auto animations =
          DecodeAnimationsSection(body(ThemeSection::kAnimations));
      ASSERT_TRUE(animations.ok()) << name << " " << animations.status();
      EXPECT_EQ(animations->empty(), name != "edge") << name;
      const auto id = DecodeThemeId(body(ThemeSection::kPalette));
      ASSERT_TRUE(id.ok()) << id.status();
      EXPECT_EQ(*id, expected);
    }
  }
}

}
}
