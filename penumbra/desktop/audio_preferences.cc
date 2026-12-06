#include "penumbra/desktop/audio_preferences.h"

#include <algorithm>
#include <cstddef>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "penumbra/interface/port_types.h"

#ifndef __APPLE__
#include <SDL3/SDL_stdinc.h>

#include <memory>
#endif

namespace penumbra::desktop {
namespace {

bool IsSubtagCharacter(char value) {
  return (value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z') ||
         (value >= '0' && value <= '9');
}

void AppendUnique(std::vector<std::string>& tags, std::string tag) {
  if (tag.empty() || std::ranges::find(tags, tag) != tags.end()) {
    return;
  }
  tags.push_back(std::move(tag));
}

std::optional<std::string> FirstNonEmpty(
    const EnvironmentReader& reader,
    std::initializer_list<std::string_view> names) {
  for (const std::string_view name : names) {
    std::optional<std::string> value = reader(name);
    if (value.has_value() && !value->empty()) {
      return value;
    }
  }
  return std::nullopt;
}

}

std::string NormaliseLocaleTag(std::string_view locale) {
  const std::size_t modifier = locale.find('@');
  if (modifier != std::string_view::npos) {
    locale = locale.substr(0, modifier);
  }
  const std::size_t codeset = locale.find('.');
  if (codeset != std::string_view::npos) {
    locale = locale.substr(0, codeset);
  }
  if (locale.empty() || locale == "C" || locale == "POSIX") {
    return {};
  }
  std::string tag;
  tag.reserve(locale.size());
  bool previous_separator = true;
  for (const char value : locale) {
    if (value == '_' || value == '-') {
      if (previous_separator) {
        return {};
      }
      tag.push_back('-');
      previous_separator = true;
    } else if (IsSubtagCharacter(value)) {
      tag.push_back(value);
      previous_separator = false;
    } else {
      return {};
    }
  }
  if (previous_separator) {
    return {};
  }
  return tag;
}

AudioPreferences ReadPosixAudioPreferences(const EnvironmentReader& reader) {
  AudioPreferences result;
  const std::optional<std::string> locale =
      FirstNonEmpty(reader, {"LC_ALL", "LC_MESSAGES", "LANG"});
  const bool locale_is_neutral =
      !locale.has_value() || NormaliseLocaleTag(*locale).empty();
  if (!locale_is_neutral) {
    const std::optional<std::string> list = reader("LANGUAGE");
    if (list.has_value()) {
      std::string_view remaining = *list;
      while (!remaining.empty()) {
        const std::size_t separator = remaining.find(':');
        AppendUnique(result.preferred_languages,
                     NormaliseLocaleTag(remaining.substr(0, separator)));
        if (separator == std::string_view::npos) {
          break;
        }
        remaining.remove_prefix(separator + 1);
      }
    }
    AppendUnique(result.preferred_languages, NormaliseLocaleTag(*locale));
  }
  return result;
}

#ifndef __APPLE__
namespace {
std::optional<std::string> ReadProcessEnvironment(std::string_view name) {
  const std::string key(name);
  const char* value =
      SDL_GetEnvironmentVariable(SDL_GetEnvironment(), key.c_str());
  if (value == nullptr) {
    return std::nullopt;
  }
  return std::string(value);
}

class PosixAudioPreferenceSource final : public AudioPreferenceSource {
 public:
  [[nodiscard]] AudioPreferences Read() const override {
    return ReadPosixAudioPreferences(ReadProcessEnvironment);
  }
};
}

std::unique_ptr<AudioPreferenceSource> CreateAudioPreferenceSource() {
  return std::make_unique<PosixAudioPreferenceSource>();
}
#endif

}
