import LuxConsumer
import LuxPlayerUI
import SwiftUI

struct StatisticsOverlay: View {
    let statistics: LuxStatistics

    var body: some View {
        VStack {
            HStack {
                VStack(alignment: .leading) {
                    ForEach(rows, id: \.name) { row in
                        Text("\(row.name): \(row.value)")
                    }
                }
                .font(.caption.monospacedDigit())
                .padding()
                .background(.black.opacity(0.7))
                .foregroundStyle(.white)
                .luxCaptionObstacle()
                .accessibilityElement(children: .combine)
                .accessibilityIdentifier("sample.statistics.overlay")
                Spacer()
            }
            Spacer()
        }
        .padding()
        .allowsHitTesting(false)
    }

    private var rows: [(name: String, value: String)] {
        let debug = statistics.unstableDebug
        let size = debug.displayWidth.flatMap { width in debug.displayHeight.map { "\(width)×\($0)" } }
        return [
            ("Display size", size),
            ("Path", debug.playbackPath.map { String(describing: $0) }),
            ("Startup", statistics.averageInitialStartupTime.map { String(format: "%.2f s", $0) }),
            ("Stalls", statistics.averagePlaybackStalledCount.map { String(format: "%.1f", $0) }),
            ("Bitrate", statistics.averagePlaybackBitrateKilobitsPerSecond.map { String(format: "%.0f kbit/s", $0) }),
            ("Rendition switches", statistics.renditionSwitchCount.map { String($0) }),
            ("Dropped frames", statistics.droppedFrames.map { String($0) }),
            ("Live latency", statistics.liveLatencyMilliseconds.map { String(format: "%.0f ms", $0) })
        ].map { ($0.0, $0.1 ?? "–") }
    }
}
