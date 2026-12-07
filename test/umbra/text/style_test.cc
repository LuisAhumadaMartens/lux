#include "umbra/text/style.h"

#include <cstdint>
#include <optional>
#include <utility>

#include "gtest/gtest.h"
#include "penumbra/interface/port_types.h"
#include "umbra/settings/platform.h"
#include "umbra/settings/settings_keys.h"
#include "umbra/settings/store.h"
#include "umbra/text/caption_preferences.h"

namespace umbra::text {
namespace {

using settings::GetRegistry;
using settings::kTextBackgroundColour;
using settings::kTextBackgroundOpacityPercent;
using settings::kTextEdge;
using settings::kTextEnabled;
using settings::kTextFontFamily;
using settings::kTextFontSizePercent;
using settings::kTextPositionOffsetPercent;
using settings::kTextStyleSource;
using settings::kTextTextColour;
using settings::kTextTextOpacityPercent;
using settings::kTextWindowColour;
using settings::kTextWindowOpacityPercent;
using settings::Layer;
using settings::Platform;
using settings::Store;
using settings::TextEdge;
using settings::TextFontFamily;
using settings::TextStyleSource;

TEST(TextStyleTest, AuthorValueSurvivesWhenNoPreferenceIsSet) {
  const settings::Store store(settings::GetRegistry(),
                              settings::Platform::kLinux);
  const settings::Snapshot preferences = store.TakeSnapshot();
  const StyleField<std::int64_t> resolved = ResolveStyleField<std::int64_t>(
      100, std::nullopt, preferences, settings::kTextFontSizePercent);
  EXPECT_EQ(resolved.value, 100);
  EXPECT_FALSE(resolved.overridden);
}

TEST(TextStyleTest, PlatformPreferenceOverridesAuthorValue) {
  const settings::Store store(settings::GetRegistry(),
                              settings::Platform::kLinux);
  const settings::Snapshot preferences = store.TakeSnapshot();
  const StyleField<std::int64_t> resolved = ResolveStyleField<std::int64_t>(
      100, 120, preferences, settings::kTextFontSizePercent);
  EXPECT_EQ(resolved.value, 120);
  EXPECT_TRUE(resolved.overridden);
}

TEST(TextStyleTest, ExplicitUserPreferenceOverridesPlatformAndAuthor) {
  settings::Store store(settings::GetRegistry(), settings::Platform::kLinux);
  ASSERT_TRUE(store
                  .Set(settings::Layer::kUser, settings::kTextFontSizePercent,
                       std::int64_t{130})
                  .ok());
  const settings::Snapshot preferences = store.TakeSnapshot();
  const StyleField<std::int64_t> resolved = ResolveStyleField<std::int64_t>(
      100, 120, preferences, settings::kTextFontSizePercent);
  EXPECT_EQ(resolved.value, 130);
  EXPECT_TRUE(resolved.overridden);
}

TEST(TextStyleTest, UnsetUserValueDoesNotOverridePlatformPreference) {
  const settings::Store store(settings::GetRegistry(),
                              settings::Platform::kLinux);
  const settings::Snapshot preferences = store.TakeSnapshot();
  const StyleField<std::int64_t> resolved = ResolveStyleField<std::int64_t>(
      100, 120, preferences, settings::kTextFontSizePercent);
  EXPECT_EQ(resolved.value, 120);
  EXPECT_TRUE(resolved.overridden);
}

TEST(TextStyleTest, SettingsSourceIgnoresPlatformAndCanBeChangedLive) {
  settings::Store store(settings::GetRegistry(), settings::Platform::kMacos);
  ASSERT_TRUE(store
                  .Set(settings::Layer::kUser, settings::kTextStyleSource,
                       settings::TextStyleSource::kSettings)
                  .ok());
  const auto settings_only = store.TakeSnapshot();
  auto resolved = ResolveStyleField<std::int64_t>(
      100, 120, settings_only, settings::kTextFontSizePercent);
  EXPECT_EQ(resolved.value, 100);
  EXPECT_FALSE(resolved.overridden);

  ASSERT_TRUE(store
                  .Set(settings::Layer::kUser, settings::kTextStyleSource,
                       settings::TextStyleSource::kPlatform)
                  .ok());
  resolved = ResolveStyleField<std::int64_t>(100, 120, store.TakeSnapshot(),
                                             settings::kTextFontSizePercent);
  EXPECT_EQ(resolved.value, 120);
  EXPECT_TRUE(resolved.overridden);
}

TEST(TextStyleTest, ExplicitDefaultStillOverridesPlatformAndAuthor) {
  settings::Store store(settings::GetRegistry(), settings::Platform::kMacos);
  ASSERT_TRUE(store
                  .Set(settings::Layer::kUser, settings::kTextFontSizePercent,
                       std::int64_t{100})
                  .ok());
  const auto resolved = ResolveStyleField<std::int64_t>(
      80, 120, store.TakeSnapshot(), settings::kTextFontSizePercent);
  EXPECT_EQ(resolved.value, 100);
  EXPECT_TRUE(resolved.overridden);
}

TEST(TextStyleTest, CaptionPresentationRespectsExplicitUserPreference) {
  settings::Store store(settings::GetRegistry(), settings::Platform::kMacos);
  auto resolved = ResolveStyleField<bool>(true, false, store.TakeSnapshot(),
                                          settings::kTextEnabled);
  EXPECT_FALSE(resolved.value);
  EXPECT_TRUE(resolved.overridden);

  ASSERT_TRUE(
      store.Set(settings::Layer::kUser, settings::kTextEnabled, true).ok());
  resolved = ResolveStyleField<bool>(true, false, store.TakeSnapshot(),
                                     settings::kTextEnabled);
  EXPECT_TRUE(resolved.value);
  EXPECT_TRUE(resolved.overridden);

  store.Reset(settings::Layer::kUser, settings::kTextEnabled);
  resolved = ResolveStyleField<bool>(true, false, store.TakeSnapshot(),
                                     settings::kTextEnabled);
  EXPECT_FALSE(resolved.value);
  EXPECT_TRUE(resolved.overridden);

  ASSERT_TRUE(
      store.Set(settings::Layer::kUser, settings::kTextEnabled, false).ok());
  resolved = ResolveStyleField<bool>(true, true, store.TakeSnapshot(),
                                     settings::kTextEnabled);
  EXPECT_FALSE(resolved.value);
  EXPECT_TRUE(resolved.overridden);
}

void ExpectColor(const std::optional<penumbra::CaptionColor>& color, int red,
                 int green, int blue) {
  ASSERT_TRUE(color.has_value());
  EXPECT_EQ(color->red, red);
  EXPECT_EQ(color->green, green);
  EXPECT_EQ(color->blue, blue);
}

void ExpectUnset(const penumbra::CaptionPreferences& preferences) {
  EXPECT_FALSE(preferences.enabled);
  EXPECT_FALSE(preferences.font_family);
  EXPECT_FALSE(preferences.font_size_scale);
  EXPECT_FALSE(preferences.text_color);
  EXPECT_FALSE(preferences.text_opacity);
  EXPECT_FALSE(preferences.background_color);
  EXPECT_FALSE(preferences.background_opacity);
  EXPECT_FALSE(preferences.window_color);
  EXPECT_FALSE(preferences.window_opacity);
  EXPECT_FALSE(preferences.edge_style);
  EXPECT_FALSE(preferences.position_offset_percent);
}

penumbra::CaptionPreferences PlatformPreferences() {
  return {
      .enabled = false,
      .font_family = penumbra::CaptionFontFamily::kCursive,
      .font_size_scale = 1.25,
      .text_color = penumbra::CaptionColor{.red = 1, .green = 2, .blue = 3},
      .text_opacity = 0.1,
      .background_color =
          penumbra::CaptionColor{.red = 4, .green = 5, .blue = 6},
      .background_opacity = 0.2,
      .window_color = penumbra::CaptionColor{.red = 7, .green = 8, .blue = 9},
      .window_opacity = 0.3,
      .edge_style = penumbra::CaptionEdgeStyle::kRaised,
      .position_offset_percent = -12,
  };
}

void ExpectPlatform(const penumbra::CaptionPreferences& preferences) {
  EXPECT_EQ(preferences.enabled, false);
  EXPECT_EQ(preferences.font_family, penumbra::CaptionFontFamily::kCursive);
  EXPECT_EQ(preferences.font_size_scale, 1.25);
  ExpectColor(preferences.text_color, 1, 2, 3);
  EXPECT_EQ(preferences.text_opacity, 0.1);
  ExpectColor(preferences.background_color, 4, 5, 6);
  EXPECT_EQ(preferences.background_opacity, 0.2);
  ExpectColor(preferences.window_color, 7, 8, 9);
  EXPECT_EQ(preferences.window_opacity, 0.3);
  EXPECT_EQ(preferences.edge_style, penumbra::CaptionEdgeStyle::kRaised);
  EXPECT_EQ(preferences.position_offset_percent, -12);
}

TEST(CaptionPreferenceResolutionTest, PlatformAndUnsetFieldsPreserveAuthor) {
  const settings::Store store(settings::GetRegistry(),
                              settings::Platform::kLinux);
  ExpectUnset(ResolveCaptionPreferences(store.TakeSnapshot(), {}));
  ExpectPlatform(
      ResolveCaptionPreferences(store.TakeSnapshot(), PlatformPreferences()));

  auto platform = PlatformPreferences();
  platform.text_color.reset();
  platform.enabled.reset();
  auto result = ResolveCaptionPreferences(store.TakeSnapshot(), platform);
  EXPECT_FALSE(result.text_color);
  EXPECT_FALSE(result.enabled);
  EXPECT_EQ(result.text_opacity, 0.1);
  ExpectColor(result.background_color, 4, 5, 6);
}

TEST(CaptionPreferenceResolutionTest, ThreeSourcePrecedence) {
  Store store(GetRegistry(), Platform::kLinux);
  const double author_size = 0.8;
  auto platform = PlatformPreferences();
  auto resolve_size = [&] {
    return ResolveCaptionPreferences(store.TakeSnapshot(), platform)
        .font_size_scale.value_or(author_size);
  };
  EXPECT_EQ(resolve_size(), 1.25);
  ASSERT_TRUE(store.Set(Layer::kUser, kTextFontSizePercent, 150).ok());
  EXPECT_EQ(resolve_size(), 1.5);
  store.Reset(Layer::kUser, kTextFontSizePercent);
  EXPECT_EQ(resolve_size(), 1.25);
  platform.font_size_scale.reset();
  EXPECT_EQ(resolve_size(), author_size);
}

TEST(CaptionPreferenceResolutionTest,
     ExplicitFieldsOverridePlatformIndependently) {
  Store store(GetRegistry(), Platform::kLinux);
  ASSERT_TRUE(store.Set(Layer::kUser, kTextEnabled, true).ok());
  ASSERT_TRUE(
      store.Set(Layer::kUser, kTextFontFamily, TextFontFamily::kMonospaceSans)
          .ok());
  ASSERT_TRUE(store.Set(Layer::kUser, kTextFontSizePercent, 275).ok());
  ASSERT_TRUE(store.Set(Layer::kUser, kTextTextColour, "#aB12ef").ok());
  ASSERT_TRUE(store.Set(Layer::kUser, kTextTextOpacityPercent, 0).ok());
  ASSERT_TRUE(store.Set(Layer::kUser, kTextBackgroundColour, "#012345").ok());
  ASSERT_TRUE(store.Set(Layer::kUser, kTextBackgroundOpacityPercent, 75).ok());
  ASSERT_TRUE(store.Set(Layer::kUser, kTextWindowColour, "#FEDCba").ok());
  ASSERT_TRUE(store.Set(Layer::kUser, kTextWindowOpacityPercent, 100).ok());
  ASSERT_TRUE(store.Set(Layer::kUser, kTextEdge, TextEdge::kDropShadow).ok());
  ASSERT_TRUE(store.Set(Layer::kUser, kTextPositionOffsetPercent, -50).ok());
  const auto platform = PlatformPreferences();
  auto result = ResolveCaptionPreferences(store.TakeSnapshot(), platform);
  EXPECT_EQ(result.enabled, true);
  EXPECT_EQ(result.font_family, penumbra::CaptionFontFamily::kMonospaceSans);
  EXPECT_EQ(result.font_size_scale, 2.75);
  ExpectColor(result.text_color, 171, 18, 239);
  EXPECT_EQ(result.text_opacity, 0.0);
  ExpectColor(result.background_color, 1, 35, 69);
  EXPECT_EQ(result.background_opacity, 0.75);
  ExpectColor(result.window_color, 254, 220, 186);
  EXPECT_EQ(result.window_opacity, 1.0);
  EXPECT_EQ(result.edge_style, penumbra::CaptionEdgeStyle::kDropShadow);
  EXPECT_EQ(result.position_offset_percent, -50);

  store.Reset(Layer::kUser, kTextTextColour);
  store.Reset(Layer::kUser, kTextBackgroundOpacityPercent);
  result = ResolveCaptionPreferences(store.TakeSnapshot(), platform);
  ExpectColor(result.text_color, 1, 2, 3);
  EXPECT_EQ(result.background_opacity, 0.2);
  EXPECT_EQ(result.text_opacity, 0.0);
  ExpectColor(result.background_color, 1, 35, 69);
  EXPECT_EQ(result.window_opacity, 1.0);

  store.Reset(Layer::kUser);
  ExpectPlatform(ResolveCaptionPreferences(store.TakeSnapshot(), platform));
  ExpectUnset(ResolveCaptionPreferences(store.TakeSnapshot(), {}));
}

TEST(CaptionPreferenceResolutionTest, ExplicitDefaultsAndSourceToggle) {
  Store store(GetRegistry(), Platform::kLinux);
  const auto platform = PlatformPreferences();
  ASSERT_TRUE(store.Set(Layer::kUser, kTextEnabled, true).ok());
  ASSERT_TRUE(
      store.Set(Layer::kUser, kTextFontFamily, TextFontFamily::kDefault).ok());
  ASSERT_TRUE(store.Set(Layer::kUser, kTextFontSizePercent, 100).ok());
  ASSERT_TRUE(store.Set(Layer::kUser, kTextTextColour, "#FFFFFF").ok());
  ASSERT_TRUE(store.Set(Layer::kUser, kTextTextOpacityPercent, 100).ok());
  ASSERT_TRUE(store.Set(Layer::kUser, kTextBackgroundColour, "#000000").ok());
  ASSERT_TRUE(store.Set(Layer::kUser, kTextBackgroundOpacityPercent, 75).ok());
  ASSERT_TRUE(store.Set(Layer::kUser, kTextWindowColour, "#000000").ok());
  ASSERT_TRUE(store.Set(Layer::kUser, kTextWindowOpacityPercent, 0).ok());
  ASSERT_TRUE(store.Set(Layer::kUser, kTextEdge, TextEdge::kNone).ok());
  ASSERT_TRUE(store.Set(Layer::kUser, kTextPositionOffsetPercent, 0).ok());
  auto result = ResolveCaptionPreferences(store.TakeSnapshot(), platform);
  EXPECT_EQ(result.enabled, true);
  EXPECT_EQ(result.font_family, penumbra::CaptionFontFamily::kDefault);
  EXPECT_EQ(result.font_size_scale, 1.0);
  ExpectColor(result.text_color, 255, 255, 255);
  EXPECT_EQ(result.text_opacity, 1.0);
  ExpectColor(result.background_color, 0, 0, 0);
  EXPECT_EQ(result.background_opacity, 0.75);
  ExpectColor(result.window_color, 0, 0, 0);
  EXPECT_EQ(result.window_opacity, 0.0);
  EXPECT_EQ(result.edge_style, penumbra::CaptionEdgeStyle::kNone);
  EXPECT_EQ(result.position_offset_percent, 0);

  store.Reset(Layer::kUser, kTextTextColour);
  ASSERT_TRUE(
      store.Set(Layer::kUser, kTextStyleSource, TextStyleSource::kSettings)
          .ok());
  result = ResolveCaptionPreferences(store.TakeSnapshot(), platform);
  EXPECT_FALSE(result.text_color);
  EXPECT_EQ(result.enabled, true);
  EXPECT_EQ(result.background_opacity, 0.75);
  store.Reset(Layer::kUser, kTextEnabled);
  EXPECT_FALSE(
      ResolveCaptionPreferences(store.TakeSnapshot(), platform).enabled);
  store.Reset(Layer::kUser, kTextStyleSource);
  result = ResolveCaptionPreferences(store.TakeSnapshot(), platform);
  ExpectColor(result.text_color, 1, 2, 3);
  EXPECT_EQ(result.enabled, false);
  EXPECT_EQ(result.background_opacity, 0.75);
}

TEST(CaptionPreferenceResolutionTest, MapsEveryFontAndEdge) {
  Store store(GetRegistry(), Platform::kLinux);
  for (const auto& [input, expected] :
       {std::pair{TextFontFamily::kDefault,
                  penumbra::CaptionFontFamily::kDefault},
        std::pair{TextFontFamily::kMonospaceSerif,
                  penumbra::CaptionFontFamily::kMonospaceSerif},
        std::pair{TextFontFamily::kProportionalSerif,
                  penumbra::CaptionFontFamily::kProportionalSerif},
        std::pair{TextFontFamily::kMonospaceSans,
                  penumbra::CaptionFontFamily::kMonospaceSans},
        std::pair{TextFontFamily::kProportionalSans,
                  penumbra::CaptionFontFamily::kProportionalSans},
        std::pair{TextFontFamily::kCasual,
                  penumbra::CaptionFontFamily::kCasual},
        std::pair{TextFontFamily::kCursive,
                  penumbra::CaptionFontFamily::kCursive},
        std::pair{TextFontFamily::kSmallCaps,
                  penumbra::CaptionFontFamily::kSmallCaps}}) {
    ASSERT_TRUE(store.Set(Layer::kUser, kTextFontFamily, input).ok());
    EXPECT_EQ(ResolveCaptionPreferences(store.TakeSnapshot(), {}).font_family,
              expected);
  }
  for (const auto& [input, expected] :
       {std::pair{TextEdge::kNone, penumbra::CaptionEdgeStyle::kNone},
        std::pair{TextEdge::kRaised, penumbra::CaptionEdgeStyle::kRaised},
        std::pair{TextEdge::kDepressed, penumbra::CaptionEdgeStyle::kDepressed},
        std::pair{TextEdge::kUniform, penumbra::CaptionEdgeStyle::kUniform},
        std::pair{TextEdge::kDropShadow,
                  penumbra::CaptionEdgeStyle::kDropShadow}}) {
    ASSERT_TRUE(store.Set(Layer::kUser, kTextEdge, input).ok());
    EXPECT_EQ(ResolveCaptionPreferences(store.TakeSnapshot(), {}).edge_style,
              expected);
  }
}

}
}
