import LuxConsumer
import LuxPlayerUI
import Observation
import UIKit

@MainActor
@Observable
final class PlaybackSession {
    let player: LuxPlayer
    let model: LuxUIModel
    let remote: LuxRemoteController
    let density: DesignTokens.Density
    private(set) var report: PlaybackReport
    private(set) var statistics: LuxStatistics?

    @ObservationIgnored private let ui: LuxUI
    @ObservationIgnored private var nowPlaying: LuxNowPlaying?
    @ObservationIgnored private let log: PlaybackLog
    @ObservationIgnored private var events: Task<Void, Never>?
    @ObservationIgnored private var loading: Task<Void, Never>?

    init(stream: String, title: String, settings: [String: String], log: PlaybackLog) throws {
        let player = try LuxPlayer()
        for (key, value) in settings {
            do {
                try player.setSetting(value, for: key)
            } catch {
                log.add("setting \(key) was refused: \(error)")
            }
        }
        let presentation: (layout: LuxUILayout, density: DesignTokens.Density) =
            switch UIDevice.current.userInterfaceIdiom {
            case .tv: (.tv, .tv)
            case .pad: (.mobile, .tablet)
            default: (.mobile, .phone)
            }
        let ui = try LuxUI(player: player, layout: presentation.layout)
        let model = LuxUIModel(ui: ui)
        self.player = player
        self.ui = ui
        self.model = model
        self.log = log
        density = presentation.density
        remote = LuxRemoteController(model: model, player: player)
        nowPlaying = LuxNowPlaying(player: player, metadata: LuxNowPlayingMetadata(title: title))
        report = PlaybackReport(stream: stream)
        report.save()
    }

    func start(_ url: String, autoplay: Bool) {
        let stream = player.events
        events = Task { [weak self] in
            for await event in stream {
                self?.receive(event)
            }
        }
        log.add("load \(url)")
        loading = Task { [weak self, player] in
            do {
                try await player.load(url)
                if autoplay {
                    try await player.play()
                }
                self?.refresh()
            } catch is CancellationError {
            } catch {
                self?.fail(error)
            }
        }
        model.send(.showControls)
        model.send(.focusChrome)
    }

    var offersPictureInPicture: Bool {
        LuxPictureInPicture.isSupported && (try? player.setting(for: LuxSettings.uiPipEnabled)) != false
    }

    func close() {
        events?.cancel()
        loading?.cancel()
        nowPlaying?.invalidate()
        ui.close()
        do {
            try player.close()
        } catch {
            log.add("close failed: \(error)")
        }
    }

    private func receive(_ event: LuxEvent) {
        switch event {
        case .timeUpdate, .progress:
            break
        default:
            let name = String(describing: event).prefix { $0 != "(" }
            log.add("\(name) at \(String(format: "%.2f", (try? player.currentTime) ?? 0))")
        }
        refresh()
    }

    private func refresh() {
        var updated = report
        updated.read(player)
        statistics = try? player.statistics
        publish(updated)
    }

    private func fail(_ error: any Error) {
        log.add("playback failed: \(error)")
        var updated = report
        updated.error = String(describing: error)
        updated.state = .failed
        publish(updated)
    }

    private func publish(_ updated: PlaybackReport) {
        guard updated != report else { return }
        report = updated
        report.save()
    }
}
