import LuxConsumer
import LuxPlayerUI
import SwiftUI
import UIKit

@main
struct RemoteHost: App {
    private let player: LuxPlayer
    private let model: LuxUIModel
    private let icons: LuxUIIcons
    private let density: DesignTokens.Density
    @State private var exited = false

    init() {
        guard let icons = LuxUIIcons(bundle: .main) else {
            fatalError("Cannot load the player icons")
        }
        self.icons = icons
        do {
            let player = try LuxPlayer()
            try player.setSetting("60000", for: "ui.controls.auto_hide_ms")
            self.player = player
            let presentation: (layout: LuxUILayout, density: DesignTokens.Density) = switch UIDevice.current.userInterfaceIdiom {
            case .tv: (.tv, .tv)
            case .pad: (.mobile, .tablet)
            default: (.mobile, .phone)
            }
            density = presentation.density
            let ui = try LuxUI(player: player, layout: presentation.layout)
            model = LuxUIModel(ui: ui, messages: LuxUIMessages(locale: Locale(identifier: "en")))
            model.send(.showControls)
            model.send(.focusChrome)
        } catch {
            fatalError("Cannot initialise the player: \(error)")
        }
    }

    private func loadClip() async {
        guard let address = ProcessInfo.processInfo.environment["LUX_REMOTE_CLIP"] else { return }
        do {
            try await player.load(address)
        } catch {
            guard !Task.isCancelled else { return }
            fatalError("Cannot load the clip: \(error)")
        }
    }

    var body: some Scene {
        WindowGroup {
            if exited {
                Text("Player closed")
                    .accessibilityIdentifier("host.closed")
            } else {
                LuxPlayerControls(
                    model: model, icons: icons, density: density,
                    remote: LuxRemoteController(model: model, player: player))
                    .task { [exit = $exited] in
                        model.effectHandler = { effect in
                            if effect == .backToApp {
                                exit.wrappedValue = true
                            }
                        }
                        await loadClip()
                    }
            }
        }
    }
}
