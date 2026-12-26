#ifndef LUX_DESKTOP_UI_DESKTOP_WINDOW_ACCESS_H_
#define LUX_DESKTOP_UI_DESKTOP_WINDOW_ACCESS_H_

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include "lux/desktop_ui/desktop_window.h"
#include "lux/desktop_ui/playback_pressure.h"
#include "umbra/ui/driver.h"

namespace umbra::base {
class TickClock;
}

namespace umbra::theme {
class ThemeStore;
}

namespace lux::desktop_ui {

class DesktopUi;
class DrawList;

namespace internal {

struct ActiveTheme {
  std::string theme;
  std::string layout;
  std::string palette;
};

class DesktopWindowAccess {
 public:
  [[nodiscard]] static ActiveTheme Theme(const DesktopWindow& window);
  static void InstallThemeStore(
      DesktopWindow& window, std::unique_ptr<umbra::theme::ThemeStore> store);
  [[nodiscard]] static bool PlayVast(
      DesktopWindow& window, std::string_view response,
      std::function<void(const std::string&)> open_click_through);
  [[nodiscard]] static const DrawList* DrawCommands(
      const DesktopWindow& window);
  [[nodiscard]] static std::uint64_t RefreshCount(const DesktopWindow& window);
  [[nodiscard]] static std::uint64_t EventCount(const DesktopWindow& window);
  [[nodiscard]] static const DesktopUi* Ui(const DesktopWindow& window);
  [[nodiscard]] static umbra::ui::UiDriver& Driver(DesktopWindow& window);
  static void SetConditionsReader(
      DesktopWindow& window, PlaybackPressureReporter::ConditionsReader read);
  [[nodiscard]] static std::unique_ptr<DesktopWindow> Create(
      umbra::player::Player& player, const DesktopWindowOptions& options,
      const umbra::base::TickClock& clock);
};

}
}

#endif
