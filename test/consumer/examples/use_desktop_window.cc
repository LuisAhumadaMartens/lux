#include "lux/desktop_ui/desktop_window.h"

int main() try {
  const lux::desktop_ui::DesktopWindowOptions options;
  const lux::desktop_ui::VideoEffect effect{.name = "cat.lux.effect.colour",
                                            .parameters = {},
                                            .blur = false,
                                            .passes = 1,
                                            .spirv = {},
                                            .msl = {}};
  using RegisterEffect = lux::desktop_ui::VideoEffectStatus (
      lux::desktop_ui::DesktopWindow::*)(const lux::desktop_ui::VideoEffect&);
  RegisterEffect const volatile register_effect =
      &lux::desktop_ui::DesktopWindow::RegisterVideoEffect;
  return options.width > 0 && options.height > 0 && !effect.name.empty() &&
                 register_effect != nullptr
             ? 0
             : 1;
} catch (...) {
  return 1;
}
