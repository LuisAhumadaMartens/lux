#ifndef PENUMBRA_DESKTOP_AUDIO_PREFERENCES_H_
#define PENUMBRA_DESKTOP_AUDIO_PREFERENCES_H_

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "penumbra/interface/port_types.h"

namespace penumbra::desktop {

class AudioPreferenceSource {
 public:
  virtual ~AudioPreferenceSource() = default;
  [[nodiscard]] virtual AudioPreferences Read() const = 0;
};

using EnvironmentReader =
    std::function<std::optional<std::string>(std::string_view name)>;

std::string NormaliseLocaleTag(std::string_view locale);

AudioPreferences ReadPosixAudioPreferences(const EnvironmentReader& reader);

std::unique_ptr<AudioPreferenceSource> CreateAudioPreferenceSource();

}

#endif
