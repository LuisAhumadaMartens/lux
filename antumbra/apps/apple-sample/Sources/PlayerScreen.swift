import LuxConsumer
import LuxPlayerUI
import SwiftUI

struct PlayerScreen: View {
    let entry: CatalogueEntry
    let options: LaunchOptions
    let settings: SettingsStore
    let log: PlaybackLog

    private let icons = LuxUIIcons(bundle: .main)

    @State private var session: PlaybackSession?
    @State private var failure = ""
    @State private var showsStatistics = false
    @State private var fullscreen = false

    @Environment(\.dismiss) private var dismiss

    var body: some View {
        ZStack {
            Color.black.ignoresSafeArea()
            if let session {
                LuxVideoView(player: session.player)
                    .ignoresSafeArea()
                LuxPlayerControls(model: session.model, icons: icons, density: session.density, remote: session.remote)
                if showsStatistics, let statistics = session.statistics {
                    StatisticsOverlay(statistics: statistics)
                }
                if options.report {
                    reportLabel(session)
                }
            } else if !failure.isEmpty {
                Text(failure)
                    .foregroundStyle(.white)
                    .accessibilityIdentifier("sample.failure")
            }
        }
        .navigationTitle(entry.title)
        .toolbar {
            Button("Statistics") {
                showsStatistics.toggle()
            }
            .accessibilityIdentifier("sample.statistics")
        }
        #if os(iOS)
        .navigationBarTitleDisplayMode(.inline)
        .toolbar(fullscreen ? .hidden : .visible, for: .navigationBar)
        .statusBarHidden(fullscreen)
        #endif
        .onAppear(perform: open)
        .onDisappear(perform: close)
    }

    private func reportLabel(_ session: PlaybackSession) -> some View {
        var report = session.report
        report.scrubPreview = session.model.viewModel.seekBar.scrub != nil
        return VStack {
            Text(report.json)
                .font(.caption2)
                .foregroundStyle(.white)
                .lineLimit(3)
                .accessibilityIdentifier("sample.report")
                .allowsHitTesting(false)
            Spacer()
        }
    }

    private func open() {
        guard session == nil else { return }
        do {
            let session = try PlaybackSession(stream: entry.id, settings: settings.overrides, log: log)
            session.model.effectHandler = { effect in
                handle(effect)
            }
            self.session = session
            session.start(entry.url, autoplay: options.autoplay)
        } catch {
            failure = "The player could not start: \(error)"
            log.add(failure)
        }
    }

    private func close() {
        session?.close()
        session = nil
    }

    private func handle(_ effect: LuxUIEffect) {
        switch effect {
        case .requestPresentation(let presentation):
            fullscreen = presentation == .fullscreen
            session?.model.notifyPresentation(fullscreen ? .fullscreen : .inline)
        case .backToApp:
            dismiss()
        default:
            log.add("unhandled player request: \(effect)")
        }
    }
}
