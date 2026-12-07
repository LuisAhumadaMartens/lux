#ifndef PENUMBRA_DESKTOP_AUDIO_PREFERENCES_MAC_H_
#define PENUMBRA_DESKTOP_AUDIO_PREFERENCES_MAC_H_

#include <MediaAccessibility/MediaAccessibility.h>

#include <memory>

#include "penumbra/desktop/audio_preferences.h"

namespace penumbra::desktop {

struct AudioPreferenceMacApi {
  decltype(&MAAudibleMediaCopyPreferredCharacteristics) characteristics =
      MAAudibleMediaCopyPreferredCharacteristics;
};

std::unique_ptr<AudioPreferenceSource> CreateAudioPreferenceSource(
    AudioPreferenceMacApi api);

}

#endif
