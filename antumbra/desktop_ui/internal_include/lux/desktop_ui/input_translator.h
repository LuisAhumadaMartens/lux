#ifndef LUX_DESKTOP_UI_INPUT_TRANSLATOR_H_
#define LUX_DESKTOP_UI_INPUT_TRANSLATOR_H_

#include <SDL3/SDL_events.h>
#include <SDL3/SDL_keycode.h>

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

#include "lux/desktop_ui/compose.h"
#include "lux/desktop_ui/layout.h"
#include "umbra/ui/input.h"

namespace lux::desktop_ui {

[[nodiscard]] std::optional<std::string> KeyName(SDL_Keycode key,
                                                 SDL_Keymod modifiers);

class InputTranslator {
 public:
  [[nodiscard]] std::vector<umbra::ui::Input> Translate(
      const SDL_Event& event, const Layout& layout, bool chrome_visible,
      bool fullscreen = false);

  [[nodiscard]] const Interaction& GetInteraction() const {
    return interaction_;
  }
  [[nodiscard]] bool Dragging() const { return drag_ != Drag::kNone; }

 private:
  enum class Drag { kNone, kSeek, kVolume };

  void OnMotion(Point point, const Layout& layout, bool chrome_visible,
                std::vector<umbra::ui::Input>& out);
  void OnButtonDown(Point point, const Layout& layout, bool chrome_visible,
                    std::vector<umbra::ui::Input>& out);
  void OnButtonUp(Point point, const Layout& layout, bool chrome_visible,
                  std::vector<umbra::ui::Input>& out);

  static void OnWheel(const SDL_MouseWheelEvent& wheel, const Layout& layout,
                      std::vector<umbra::ui::Input>& out);
  bool OnMenuButton(Point point, const Layout& layout, bool pressed,
                    std::vector<umbra::ui::Input>& out);

  Interaction interaction_;
  std::optional<std::size_t> menu_press_;
  bool menu_dismiss_ = false;
  Drag drag_ = Drag::kNone;
  bool pointer_in_band_ = false;
  bool press_started_on_video_ = false;
};

}

#endif
