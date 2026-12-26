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

    @Environment(\.dismiss) private var dismiss

    var body: some View {
        ZStack {
            Color.black.ignoresSafeArea()
            if let session {
                LuxPlayerView(
                    player: session.player, model: session.model, icons: icons, density: session.density,
                    remote: session.remote, allowsPictureInPicture: true)
                .ignoresSafeArea()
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
            if let session, session.offersPictureInPicture {
                ToolbarItem(placement: pictureInPicturePlacement) {
                    Button("Picture in Picture", systemImage: "pip.enter") {
                        session.model.send(.togglePictureInPicture)
                    }
                    .accessibilityIdentifier("sample.pip")
                }
            }
            ToolbarItem {
                LuxRoutePickerView()
                    .frame(width: 44, height: 44)
                    .accessibilityIdentifier("sample.airplay")
            }
            ToolbarItem {
                statisticsButton
            }
        }
        #if os(iOS)
        .navigationBarTitleDisplayMode(.inline)
        #endif
        .onAppear(perform: open)
        .onDisappear(perform: close)
    }

    private var statisticsButton: some View {
        Button("Statistics") {
            showsStatistics.toggle()
        }
        .accessibilityIdentifier("sample.statistics")
    }

    private var pictureInPicturePlacement: ToolbarItemPlacement {
        #if os(iOS)
        .topBarLeading
        #else
        .automatic
        #endif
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
            let session = try PlaybackSession(
                stream: entry.id, title: entry.title, settings: settings.overrides, log: log)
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
        case .backToApp:
            dismiss()
        default:
            log.add("unhandled player request: \(effect)")
        }
    }
}
