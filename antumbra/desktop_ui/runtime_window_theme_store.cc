#include <memory>

#include "lux/desktop_ui/window_theme_store.h"
#include "penumbra/interface/crypto_provider.h"
#include "umbra/theme/embedded_themes.h"
#include "umbra/theme/store.h"

namespace lux::desktop_ui {

std::unique_ptr<umbra::theme::ThemeStore> MakeWindowThemeStore(
    const std::shared_ptr<penumbra::CryptoProvider>& crypto) {
  return umbra::theme::MakeRuntimeThemeStore(umbra::theme::EmbeddedThemes(),
                                             crypto);
}

}
