#ifndef LUX_DESKTOP_UI_DESKTOP_WINDOW_ACCESS_H_
#define LUX_DESKTOP_UI_DESKTOP_WINDOW_ACCESS_H_

#include <cstdint>
#include <memory>

#include "lux/desktop_ui/desktop_window.h"

namespace umbra::base {
class TickClock;
}

namespace umbra::ui {
class UiDriver;
}

namespace lux::desktop_ui {

class DesktopUi;
class DrawList;

namespace internal {

class DesktopWindowAccess {
 public:
  [[nodiscard]] static const DrawList* DrawCommands(
      const DesktopWindow& window);
  [[nodiscard]] static std::uint64_t RefreshCount(const DesktopWindow& window);
  [[nodiscard]] static std::uint64_t EventCount(const DesktopWindow& window);
  [[nodiscard]] static const DesktopUi* Ui(const DesktopWindow& window);
  [[nodiscard]] static umbra::ui::UiDriver& Driver(DesktopWindow& window);
  [[nodiscard]] static std::unique_ptr<DesktopWindow> Create(
      umbra::player::Player& player, const DesktopWindowOptions& options,
      const umbra::base::TickClock& clock);
};

}
}

#endif
