import SwiftUI

enum LuxUITimeSide {
    case primary
    case secondary
}

enum LuxUIClock {
    private static let microsecondsPerHour: Int64 = 3_600_000_000

    static func format(_ microseconds: Int64, withHours: Bool) -> String {
        let total = max(microseconds, 0) / 1_000_000
        let seconds = String(format: "%02d", Int(total % 60))
        if withHours {
            return "\(total / 3600):\(String(format: "%02d", Int(total / 60 % 60))):\(seconds)"
        }
        return "\(total / 60):\(seconds)"
    }

    static func text(
        seekBar: LuxUISeekBar, mode: String, side: LuxUITimeSide, combined: Bool, positionMicroseconds: Int64,
        messages: LuxUIMessages, remainingFromMicroseconds: Int64? = nil
    ) -> String {
        let primary = side == .primary
        if seekBar.live {
            guard primary, !seekBar.atLiveEdge else { return "" }
            let end = seekBar.windowMicroseconds.count == 2 ? seekBar.windowMicroseconds[1] : positionMicroseconds
            let behind = max(end - positionMicroseconds, 0)
            return messages.string(
                for: "time.behind_live",
                args: ["clock": .string(format(behind, withHours: behind >= microsecondsPerHour))])
        }
        let duration = seekBar.durationKnown ? seekBar.durationMicroseconds : 0
        let withHours = duration >= microsecondsPerHour
        let elapsed = format(positionMicroseconds, withHours: withHours)
        let total = format(duration, withHours: withHours)
        let remaining =
            "-" + format(max(duration - (remainingFromMicroseconds ?? positionMicroseconds), 0), withHours: withHours)
        switch mode {
        case "elapsed_remaining":
            return primary ? "\(elapsed) / \(remaining)" : ""
        case "split_total", "split_remaining":
            let farEnd = mode == "split_total" ? total : remaining
            if !primary {
                return farEnd
            }
            return combined ? "\(elapsed) / \(farEnd)" : elapsed
        case "remaining":
            return primary ? remaining : ""
        default:
            return primary ? "\(elapsed) / \(total)" : ""
        }
    }

    static func widestText(
        seekBar: LuxUISeekBar, mode: String, side: LuxUITimeSide, combined: Bool, messages: LuxUIMessages,
        positionMicroseconds: Int64 = 0
    ) -> String {
        var reserved = seekBar
        var elapsed = max(seekBar.durationKnown ? seekBar.durationMicroseconds : 0, positionMicroseconds)
        if seekBar.live {
            reserved = seekBar.treatedAsBehindLive()
            elapsed = 0
        }
        let text = self.text(
            seekBar: reserved, mode: mode, side: side, combined: combined, positionMicroseconds: elapsed,
            messages: messages, remainingFromMicroseconds: 0)
        return String(text.map { $0.isASCII && $0.isNumber ? "0" : $0 })
    }
}

extension LuxUISeekBar {
    func treatedAsBehindLive() -> LuxUISeekBar {
        LuxUISeekBar(
            version: version, playhead: playhead, durationMicroseconds: durationMicroseconds,
            durationKnown: durationKnown, live: live, atLiveEdge: false, windowMicroseconds: windowMicroseconds,
            bufferedMicroseconds: bufferedMicroseconds, adMarkers: adMarkers, scrub: scrub)
    }
}

struct LuxUIDigitText: View {
    let text: String

    var body: some View {
        HStack(spacing: 0) {
            ForEach(Array(text.enumerated()), id: \.offset) { entry in
                cell(entry.element)
            }
        }
        .monospacedDigit()
        .fixedSize()
        .environment(\.layoutDirection, .leftToRight)
        .accessibilityRepresentation {
            Text(verbatim: text)
        }
    }

    @ViewBuilder
    private func cell(_ character: Character) -> some View {
        if character.isASCII && character.isNumber {
            ZStack {
                ForEach(0..<10, id: \.self) { digit in
                    Text(verbatim: String(digit)).hidden()
                }
                Text(verbatim: String(character))
            }
        } else {
            Text(verbatim: String(character))
        }
    }
}

struct LuxUITimeView: View {
    let model: LuxUIModel
    let theme: LuxUITheme
    let side: LuxUITimeSide
    let combined: Bool

    var body: some View {
        TimelineView(.periodic(from: .now, by: 0.25)) { _ in
            content(position: model.viewModel.seekBar.positionMicroseconds(at: model.nowMicroseconds()))
        }
    }

    @ViewBuilder
    private func content(position: Int64) -> some View {
        let seekBar = model.viewModel.seekBar
        let mode = model.viewModel.progress.timeMode
        let widest = LuxUIClock.widestText(
            seekBar: seekBar, mode: mode, side: side, combined: combined, messages: model.messages,
            positionMicroseconds: position)
        let shown = LuxUIClock.text(
            seekBar: seekBar, mode: mode, side: side, combined: combined, positionMicroseconds: position,
            messages: model.messages)
        if !widest.isEmpty {
            chip(widest: widest, shown: shown)
        }
    }

    @ViewBuilder
    private func chip(widest: String, shown: String) -> some View {
        let label = ViewThatFits(in: .horizontal) {
            ZStack(alignment: .leading) {
                LuxUIDigitText(text: widest).hidden()
                LuxUIDigitText(text: shown)
            }
            Text(verbatim: shown)
                .monospacedDigit()
                .lineLimit(1)
                .minimumScaleFactor(0.5)
                .environment(\.layoutDirection, .leftToRight)
        }
        .luxFont(theme)
        .padding(.horizontal, theme.spacingSmall)
        .padding(.vertical, theme.spacingTight)
        .foregroundStyle(theme.buttonForeground(enabled: true, pressed: false))
        .background(
            theme.buttonBackground(enabled: true, pressed: false),
            in: RoundedRectangle(cornerRadius: theme.buttonRadius))
        .opacity(shown.isEmpty ? 0 : 1)
        Group {
            if model.viewModel.progress.timeToggle, !LuxUIPlatform.isTelevision {
                Button {
                    model.send(.cycleTimeMode)
                } label: {
                    label
                }
                .buttonStyle(.plain)
                .accessibilityLabel(shown)
            } else {
                label
                    .accessibilityElement(children: .ignore)
                    .accessibilityLabel(shown)
                    .accessibilityAddTraits(.isStaticText)
            }
        }
        .accessibilityHidden(shown.isEmpty)
        .accessibilityIdentifier(side == .primary ? "lux.time.primary" : "lux.time.secondary")
    }
}
