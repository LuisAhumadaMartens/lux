#include "umbra/text/style.h"

#include <cstdint>
#include <optional>

#include "gtest/gtest.h"
#include "umbra/settings/platform.h"
#include "umbra/settings/settings_keys.h"
#include "umbra/settings/store.h"

namespace umbra::text {
namespace {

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

}
}
