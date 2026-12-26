#ifndef LUX_DESKTOP_UI_INPUT_TRANSLATOR_H_
#define LUX_DESKTOP_UI_INPUT_TRANSLATOR_H_

#include <SDL3/SDL_events.h>
#include <SDL3/SDL_keycode.h>
#include <SDL3/SDL_mouse.h>

#include <cstddef>
#include <optional>
#include <span>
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
      bool fullscreen = false, std::span<const std::string> seek_devices = {});

  [[nodiscard]] const Interaction& GetInteraction() const {
    return interaction_;
  }
  [[nodiscard]] bool Dragging() const { return drag_ != Drag::kNone; }

 private:
  enum class Drag { kNone, kSeek, kVolume };

  struct SurfaceClick {
    SDL_MouseID device;
    int step;

    friend bool operator==(const SurfaceClick&, const SurfaceClick&) = default;
  };

  void ReportTrackDistance(Point point, const Layout& layout,
                           std::vector<umbra::ui::Input>& out);
  void Leave(std::vector<umbra::ui::Input>& out);
  void OnMotion(Point point, bool touch, const Layout& layout,
                bool chrome_visible, std::vector<umbra::ui::Input>& out);
  void OnButtonDown(Point point, const Layout& layout, bool chrome_visible,
                    std::vector<umbra::ui::Input>& out);
  void OnButtonUp(const SDL_MouseButtonEvent& button, const Layout& layout,
                  bool chrome_visible,
                  std::span<const std::string> seek_devices,
                  std::vector<umbra::ui::Input>& out);

  void OnSurfaceRelease(const SDL_MouseButtonEvent& button, Point point,
                        const Layout& layout,
                        const std::optional<SurfaceClick>& previous,
                        std::span<const std::string> seek_devices,
                        std::vector<umbra::ui::Input>& out);

  void CancelPress(std::vector<umbra::ui::Input>& out);
  static void OnWheel(const SDL_MouseWheelEvent& wheel, const Layout& layout,
                      std::vector<umbra::ui::Input>& out);
  bool OnMenuButton(Point point, const Layout& layout, bool pressed,
                    std::vector<umbra::ui::Input>& out);

  Interaction interaction_;
  std::optional<std::size_t> menu_press_;
  std::optional<SurfaceClick> surface_click_;
  std::optional<SDL_MouseButtonEvent> held_touch_release_;
  bool menu_dismiss_ = false;
  Drag drag_ = Drag::kNone;
  bool pointer_in_band_ = false;
  bool track_reported_ = false;
  bool press_started_on_video_ = false;
  bool chrome_visible_at_press_ = false;
};

}

#endif
