import Foundation
import LuxConsumer

@MainActor
func useTheme(_ bundle: Data, on player: LuxPlayer) throws -> LuxThemeReport? {
    let registration = try player.registerTheme(bundle)
    guard registration.registered == true else {
        return registration
    }
    try player.setSetting(registration.id, for: LuxSettings.uiThemeId)
    return try player.themeReport
}
