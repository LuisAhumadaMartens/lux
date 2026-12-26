#ifndef LUX_DESKTOP_UI_WINDOW_THEME_STORE_H_
#define LUX_DESKTOP_UI_WINDOW_THEME_STORE_H_

#include <memory>

#include "penumbra/interface/crypto_provider.h"
#include "umbra/theme/store.h"

namespace lux::desktop_ui {

[[nodiscard]] std::unique_ptr<umbra::theme::ThemeStore> MakeWindowThemeStore(
    const std::shared_ptr<penumbra::CryptoProvider>& crypto);

}

#endif
