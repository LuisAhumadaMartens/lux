#include "umbra/ui/keyboard_map.h"

#include <optional>
#include <string_view>

#include "umbra/ui/input.h"

namespace umbra::ui {

std::optional<Intent> KeyToIntent(std::string_view key) {
  for (const KeyBinding& binding : kKeyboardMap) {
    if (binding.key == key) {
      return binding.intent;
    }
  }
  return std::nullopt;
}

}
