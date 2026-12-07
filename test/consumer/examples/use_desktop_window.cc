#include "lux/desktop_ui/desktop_window.h"

int main() {
  const lux::desktop_ui::DesktopWindowOptions options;
  return options.width > 0 && options.height > 0 ? 0 : 1;
}
