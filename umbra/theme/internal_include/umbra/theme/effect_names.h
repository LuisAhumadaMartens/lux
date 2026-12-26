#ifndef UMBRA_THEME_EFFECT_NAMES_H_
#define UMBRA_THEME_EFFECT_NAMES_H_

#include <algorithm>
#include <cstddef>
#include <string_view>

namespace umbra::theme {

inline constexpr std::size_t kMaxEffectNameLength = 128;
inline constexpr std::size_t kMaxEffectParameterNameLength = 32;

namespace effect_names {

[[nodiscard]] inline bool IsLabel(std::string_view label, bool underscores) {
  if (label.empty() || label.front() < 'a' || label.front() > 'z') {
    return false;
  }
  return std::ranges::all_of(label, [underscores](char letter) {
    return (letter >= 'a' && letter <= 'z') ||
           (letter >= '0' && letter <= '9') || (underscores && letter == '_');
  });
}

}

[[nodiscard]] inline bool IsEffectName(std::string_view name) {
  constexpr std::size_t kMinLabels = 3;
  constexpr std::size_t kMaxLabels = 8;
  if (name.size() > kMaxEffectNameLength) {
    return false;
  }
  std::size_t labels = 0;
  while (true) {
    const std::size_t dot = name.find('.');
    if (!effect_names::IsLabel(name.substr(0, dot), labels > 0)) {
      return false;
    }
    ++labels;
    if (dot == std::string_view::npos) {
      break;
    }
    name.remove_prefix(dot + 1);
  }
  return labels >= kMinLabels && labels <= kMaxLabels;
}

[[nodiscard]] inline bool IsEffectParameterName(std::string_view name) {
  return name.size() <= kMaxEffectParameterNameLength &&
         effect_names::IsLabel(name, true);
}

}

#endif
