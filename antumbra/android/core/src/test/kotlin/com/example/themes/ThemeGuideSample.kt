package com.example.themes

import cat.lux.core.LuxPlayer
import cat.lux.core.LuxThemeReport
import cat.lux.settings.LuxSettings

fun useTheme(player: LuxPlayer, bundle: ByteArray): LuxThemeReport? {
    val registration = player.registerTheme(bundle)
    if (registration.registered != true) {
        return registration
    }
    player.setSetting(LuxSettings.UI_THEME_ID, registration.id)
    return player.themeReport
}
