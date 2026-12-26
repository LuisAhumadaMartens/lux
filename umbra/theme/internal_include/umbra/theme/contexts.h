#ifndef UMBRA_THEME_CONTEXTS_H_
#define UMBRA_THEME_CONTEXTS_H_

#include <string>
#include <string_view>

namespace umbra::theme {

inline constexpr std::string_view kMediaScheme = "dark";

struct Contexts {
  std::string scheme = "dark";
  bool high_contrast = false;
  std::string density = "desktop";
  bool reduced_motion = false;
  bool hdr = false;
  friend bool operator==(const Contexts&, const Contexts&) = default;
};

}

#endif
