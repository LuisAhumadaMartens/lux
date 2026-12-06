#include "penumbra/desktop/audio_preferences.h"

#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "gtest/gtest.h"

#ifdef __APPLE__
#include <CoreFoundation/CFArray.h>
#include <CoreFoundation/CFBase.h>
#include <CoreFoundation/CFString.h>
#include <MediaAccessibility/MAAudibleMedia.h>

#include <array>

#include "penumbra/desktop/audio_preferences_mac.h"
#endif

namespace penumbra::desktop {
namespace {

EnvironmentReader Environment(std::map<std::string, std::string> values) {
  return [values = std::move(values)](
             std::string_view name) -> std::optional<std::string> {
    const auto found = values.find(std::string(name));
    if (found == values.end()) {
      return std::nullopt;
    }
    return found->second;
  };
}

using Tags = std::vector<std::string>;

TEST(NormaliseLocaleTagTest, ConvertsPosixLocalesToLanguageTags) {
  EXPECT_EQ(NormaliseLocaleTag("en_US.UTF-8"), "en-US");
  EXPECT_EQ(NormaliseLocaleTag("sr_RS@latin"), "sr-RS");
  EXPECT_EQ(NormaliseLocaleTag("de"), "de");
  EXPECT_EQ(NormaliseLocaleTag("zh-Hans-CN"), "zh-Hans-CN");
  EXPECT_EQ(NormaliseLocaleTag("es_419.UTF-8@euro"), "es-419");
}

TEST(NormaliseLocaleTagTest, RejectsNeutralAndMalformedLocales) {
  EXPECT_EQ(NormaliseLocaleTag(""), "");
  EXPECT_EQ(NormaliseLocaleTag("C"), "");
  EXPECT_EQ(NormaliseLocaleTag("C.UTF-8"), "");
  EXPECT_EQ(NormaliseLocaleTag("POSIX"), "");
  EXPECT_EQ(NormaliseLocaleTag("en__US"), "");
  EXPECT_EQ(NormaliseLocaleTag("_US"), "");
  EXPECT_EQ(NormaliseLocaleTag("en_"), "");
  EXPECT_EQ(NormaliseLocaleTag("en US"), "");
  EXPECT_EQ(NormaliseLocaleTag("../etc"), "");
}

TEST(ReadPosixAudioPreferencesTest, UsesTheLocaleVariablesInPrecedenceOrder) {
  EXPECT_EQ(ReadPosixAudioPreferences(
                Environment({{"LANG", "fr_FR.UTF-8"}, {"LC_ALL", "de_DE"}}))
                .preferred_languages,
            (Tags{"de-DE"}));
  EXPECT_EQ(ReadPosixAudioPreferences(
                Environment({{"LANG", "fr_FR"}, {"LC_MESSAGES", "it_IT"}}))
                .preferred_languages,
            (Tags{"it-IT"}));
  EXPECT_EQ(ReadPosixAudioPreferences(Environment({{"LANG", "fr_FR"}}))
                .preferred_languages,
            (Tags{"fr-FR"}));
}

TEST(ReadPosixAudioPreferencesTest, SkipsEmptyVariables) {
  EXPECT_EQ(ReadPosixAudioPreferences(
                Environment({{"LC_ALL", ""}, {"LANG", "pt_BR"}}))
                .preferred_languages,
            (Tags{"pt-BR"}));
}

TEST(ReadPosixAudioPreferencesTest, LanguageListLeadsAndDeduplicates) {
  const AudioPreferences preferences = ReadPosixAudioPreferences(Environment(
      {{"LANGUAGE", "es_MX:es:en_GB:es"}, {"LANG", "en_GB.UTF-8"}}));
  EXPECT_EQ(preferences.preferred_languages, (Tags{"es-MX", "es", "en-GB"}));
  EXPECT_FALSE(preferences.prefers_audio_descriptions);
}

TEST(ReadPosixAudioPreferencesTest, IgnoresTheLanguageListInTheNeutralLocale) {
  EXPECT_TRUE(ReadPosixAudioPreferences(
                  Environment({{"LANGUAGE", "es:en"}, {"LANG", "C"}}))
                  .preferred_languages.empty());
  EXPECT_TRUE(ReadPosixAudioPreferences(Environment({{"LANGUAGE", "es:en"}}))
                  .preferred_languages.empty());
}

TEST(ReadPosixAudioPreferencesTest, DropsMalformedListEntries) {
  EXPECT_EQ(
      ReadPosixAudioPreferences(
          Environment({{"LANGUAGE", "::es::bad tag:fr:"}, {"LANG", "en_US"}}))
          .preferred_languages,
      (Tags{"es", "fr", "en-US"}));
}

TEST(ReadPosixAudioPreferencesTest, EmptyEnvironmentExpressesNoPreference) {
  const AudioPreferences preferences =
      ReadPosixAudioPreferences(Environment({}));
  EXPECT_TRUE(preferences.preferred_languages.empty());
  EXPECT_FALSE(preferences.prefers_audio_descriptions);
}

TEST(AudioPreferenceSourceTest, ProcessSourceReturnsWellFormedTags) {
  const auto source = CreateAudioPreferenceSource();
  ASSERT_NE(source, nullptr);
  for (const std::string& tag : source->Read().preferred_languages) {
    EXPECT_EQ(NormaliseLocaleTag(tag), tag);
  }
}

#ifdef __APPLE__

CFArrayRef NoCharacteristics() { return nullptr; }

CFArrayRef OtherCharacteristics() {
  std::array<const void*, 1> values = {CFSTR("public.other")};
  return CFArrayCreate(kCFAllocatorDefault, values.data(), 1,
                       &kCFTypeArrayCallBacks);
}

CFArrayRef DescriptionCharacteristics() {
  std::array<const void*, 2> values = {
      CFSTR("public.other"),
      MAMediaCharacteristicDescribesVideoForAccessibility};
  return CFArrayCreate(kCFAllocatorDefault, values.data(), 2,
                       &kCFTypeArrayCallBacks);
}

TEST(MacAudioPreferenceSourceTest, ReadsTheAudioDescriptionCharacteristic) {
  EXPECT_FALSE(CreateAudioPreferenceSource(
                   AudioPreferenceMacApi{.characteristics = NoCharacteristics})
                   ->Read()
                   .prefers_audio_descriptions);
  EXPECT_FALSE(
      CreateAudioPreferenceSource(
          AudioPreferenceMacApi{.characteristics = OtherCharacteristics})
          ->Read()
          .prefers_audio_descriptions);
  EXPECT_TRUE(
      CreateAudioPreferenceSource(
          AudioPreferenceMacApi{.characteristics = DescriptionCharacteristics})
          ->Read()
          .prefers_audio_descriptions);
}

TEST(MacAudioPreferenceSourceTest, ReadsTheUserLanguageList) {
  const AudioPreferences preferences =
      CreateAudioPreferenceSource(
          AudioPreferenceMacApi{.characteristics = NoCharacteristics})
          ->Read();
  EXPECT_FALSE(preferences.preferred_languages.empty());
  for (const std::string& tag : preferences.preferred_languages) {
    EXPECT_EQ(NormaliseLocaleTag(tag), tag);
  }
}

#endif

}
}
