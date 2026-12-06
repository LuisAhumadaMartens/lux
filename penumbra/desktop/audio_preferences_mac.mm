#include "penumbra/desktop/audio_preferences_mac.h"

#import <Foundation/Foundation.h>
#import <MediaAccessibility/MediaAccessibility.h>

#include <memory>
#include <string>
#include <utility>

namespace penumbra::desktop {
namespace {

class MacAudioPreferenceSource final : public AudioPreferenceSource {
 public:
  explicit MacAudioPreferenceSource(AudioPreferenceMacApi api) : api_(api) {}

  [[nodiscard]] AudioPreferences Read() const override {
    AudioPreferences result;
    for (NSString* language in [NSLocale preferredLanguages]) {
      std::string tag = NormaliseLocaleTag(language.UTF8String);
      if (!tag.empty()) {
        result.preferred_languages.push_back(std::move(tag));
      }
    }
    CFArrayRef characteristics = api_.characteristics();
    if (characteristics != nullptr) {
      result.prefers_audio_descriptions =
          CFArrayContainsValue(characteristics, CFRangeMake(0, CFArrayGetCount(characteristics)),
                               MAMediaCharacteristicDescribesVideoForAccessibility);
      CFRelease(characteristics);
    }
    return result;
  }

 private:
  AudioPreferenceMacApi api_;
};

}

std::unique_ptr<AudioPreferenceSource> CreateAudioPreferenceSource() {
  return CreateAudioPreferenceSource(AudioPreferenceMacApi{});
}

std::unique_ptr<AudioPreferenceSource> CreateAudioPreferenceSource(AudioPreferenceMacApi api) {
  return std::make_unique<MacAudioPreferenceSource>(api);
}

}
