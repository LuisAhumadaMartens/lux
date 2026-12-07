#ifndef LUX_DESKTOP_UI_DESKTOP_WINDOW_ACCESS_H_
#define LUX_DESKTOP_UI_DESKTOP_WINDOW_ACCESS_H_

namespace umbra::ui {
class UiMachine;
}

namespace lux::desktop_ui {

class DesktopUi;
class DesktopWindow;
class DrawList;

namespace internal {

class DesktopWindowAccess {
 public:
  [[nodiscard]] static const DrawList* DrawCommands(
      const DesktopWindow& window);
  [[nodiscard]] static const DesktopUi* Ui(const DesktopWindow& window);
  [[nodiscard]] static umbra::ui::UiMachine& Machine(DesktopWindow& window);
};

}
}

#endif
