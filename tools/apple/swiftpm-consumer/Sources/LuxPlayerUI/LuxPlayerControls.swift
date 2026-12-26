import LuxConsumer
import SwiftUI
#if os(iOS)
import UIKit
#endif

public struct LuxPlayerControls: View {
    private let model: LuxUIModel
    private let icons: LuxUIIcons?
    private let overrides: DesignTokens.Overrides
    private let density: DesignTokens.Density

    @State private var ownedRemote: LuxRemoteController
    @FocusState private var focused: String?

    @Environment(\.colorScheme) private var colorScheme
    @Environment(\.colorSchemeContrast) private var contrast
    @Environment(\.accessibilityReduceMotion) private var reduceMotion

    public init(
        model: LuxUIModel,
        icons: LuxUIIcons? = nil,
        density: DesignTokens.Density = .phone,
        overrides: DesignTokens.Overrides = DesignTokens.Overrides(),
        remote: LuxRemoteController? = nil
    ) {
        self.model = model
        _ownedRemote = State(initialValue: remote ?? LuxRemoteController(target: model))
        self.icons = icons
        self.density = density
        self.overrides = overrides
    }

    private var theme: LuxUITheme {
        LuxUITheme(
            context: LuxUITheme.context(
                colorScheme: colorScheme, contrast: contrast, reduceMotion: reduceMotion, density: density),
            overrides: overrides)
    }

    public var body: some View {
        let theme = theme
        let modes = model.viewModel.modes
        let remote = ownedRemote
        ZStack {
            if !modes.ad.active {
                LuxUITouchSurface(model: model)
            }
            if !modes.chromeVisible, !modes.ad.active, !model.viewModel.menu.open, modes.error == nil {
                LuxUIRemoteSurface(remote: remote)
            }
            if modes.chromeVisible {
                VStack(spacing: 0) {
                    Spacer(minLength: 0)
                    LuxUIControlBar(model: model, icons: icons, theme: theme.onScrim, remote: remote, focus: $focused)
                        .luxCaptionObstacle()
                        .modifier(LuxUIControlBarHeight(model: model))
                }
            }
            if modes.spinner {
                ProgressView()
                    .progressViewStyle(.circular)
                    .tint(theme.onScrim.tokens.lux_token_color_stext_sprimary.luxColor)
                    .luxCaptionObstacle()
                    .accessibilityIdentifier("lux.spinner")
                    .allowsHitTesting(false)
            }
            if let error = modes.error {
                LuxUIErrorPanel(error: error, model: model, theme: theme)
                    .luxCaptionObstacle()
            }
            if model.viewModel.menu.open {
                LuxUIMenuView(model: model, theme: theme)
            }
        }
        .environment(\.layoutDirection, modes.rtl ? .rightToLeft : .leftToRight)
        .modifier(LuxUIRemoteCommands(remote: remote))
        .onChange(of: model.viewModel.announcements.queue.last?.sequence) {
            announceLatest()
        }
        .onChange(of: model.viewModel.focus.target) {
            if focused != model.viewModel.focus.target {
                focused = model.viewModel.focus.target
            }
        }
        .onChange(of: focused) {
            mirrorFocus()
        }
        .onChange(of: modes.chromeVisible) {
            if modes.chromeVisible, model.viewModel.focus.target == nil {
                model.send(.focusChrome)
            }
        }
    }

    private func mirrorFocus() {
        guard let name = focused, name != model.viewModel.focus.target,
              let control = model.viewModel.control(named: name), control.isFocusTarget
        else { return }
        model.send(.focus(controlID: Int32(control.controlID)))
    }

    private func announceLatest() {
        guard let latest = model.viewModel.announcements.queue.last else { return }
        let text = model.messages.string(for: latest.key, args: latest.args)
        var announcement = AttributedString(text)
        announcement.accessibilitySpeechAnnouncementPriority = latest.politeness == "assertive" ? .high : .default
        AccessibilityNotification.Announcement(announcement).post()
    }
}

struct LuxUIControlBar: View {
    let model: LuxUIModel
    let icons: LuxUIIcons?
    let theme: LuxUITheme
    let remote: LuxRemoteController
    let focus: FocusState<String?>.Binding

    var body: some View {
        let controls = model.viewModel.controls.items.filter(\.visible)
        let progress = controls.filter { $0.slot == "progress" }
        let leading = controls.filter { $0.slot == "leading" }
        let trailing = controls.filter { $0.slot == "trailing" }
        let tokens = theme.tokens
        VStack(spacing: tokens.lux_token_spacing_ssmall) {
            ForEach(progress) { control in
                LuxUIControlView(control: control, model: model, icons: icons, theme: theme, remote: remote, focus: focus)
            }
            ViewThatFits(in: .horizontal) {
                HStack(spacing: tokens.lux_token_spacing_smedium) {
                    controlViews(leading)
                    Spacer(minLength: 0)
                    controlViews(trailing)
                }
                LazyVGrid(
                    columns: Array(repeating: GridItem(.flexible(), spacing: tokens.lux_token_spacing_smedium), count: 2),
                    spacing: tokens.lux_token_spacing_smedium
                ) {
                    controlViews(leading + trailing)
                }
            }
        }
        .padding(tokens.lux_token_spacing_smedium)
        .background(tokens.lux_token_color_ssurface_sscrim.luxColor)
        .modifier(LuxUIFocusSection())
        .accessibilityElement(children: .contain)
        .accessibilityIdentifier("lux.controls")
        .environment(\.layoutDirection, model.viewModel.modes.controlBarRightToLeft ? .rightToLeft : .leftToRight)
    }

    private func controlViews(_ controls: [LuxUIControl]) -> some View {
        ForEach(controls) { control in
            LuxUIControlView(control: control, model: model, icons: icons, theme: theme, remote: remote, focus: focus)
        }
    }
}

struct LuxUIControlBarHeight: ViewModifier {
    let model: LuxUIModel

    @State private var measured: CGFloat = 0

    func body(content: Content) -> some View {
        content
            .onGeometryChange(for: CGFloat.self) { proxy in
                proxy.size.height
            } action: { height in
                measured = height
                model.controlBarHeight = height
            }
            .onAppear {
                if measured > 0 {
                    model.controlBarHeight = measured
                }
            }
            .onDisappear {
                model.controlBarHeight = 0
            }
    }
}

struct LuxUIControlView: View {
    let control: LuxUIControl
    let model: LuxUIModel
    let icons: LuxUIIcons?
    let theme: LuxUITheme
    let remote: LuxRemoteController
    let focus: FocusState<String?>.Binding

    @ScaledMetric private var minimumTarget: CGFloat = 44

    var body: some View {
        let tokens = theme.tokens
        let label = model.messages.string(for: control.labelKey)
        if control.role == "slider" {
            LuxUISlider(control: control, model: model, theme: theme, label: label, remote: remote, focus: focus)
        } else {
            Button {
                model.send(control.kind == "custom" ? .activateCustom(controlID: Int32(control.controlID))
                                                     : .activate(controlID: Int32(control.controlID)))
            } label: {
                icon(label: label)
                    .frame(minWidth: max(minimumTarget, tokens.lux_token_target_sminimum), minHeight: max(minimumTarget, tokens.lux_token_target_sminimum))
                    .foregroundStyle(
                        (control.enabled
                            ? tokens.lux_token_color_stext_sprimary
                            : tokens.lux_token_color_stext_sdisabled).luxColor)
            }
            .buttonStyle(.plain)
            .disabled(!control.enabled)
            .modifier(LuxUIFocusBinding(focus: focus, name: control.isFocusTarget ? control.name : nil))
            .accessibilityLabel(label)
            .accessibilityAddTraits(control.pressed == true ? [.isButton, .isSelected] : .isButton)
            .accessibilityIdentifier("lux.control.\(control.name)")
        }
    }

    @ViewBuilder
    private func icon(label: String) -> some View {
        if let image = icons?.image(for: control.iconToken) {
            image.renderingMode(.template).resizable().scaledToFit()
                .environment(\.layoutDirection, .leftToRight)
                .frame(width: minimumTarget * 0.6, height: minimumTarget * 0.6)
        } else {
            Text(label).font(.body)
        }
    }
}

struct LuxUISlider: View {
    let control: LuxUIControl
    let model: LuxUIModel
    let theme: LuxUITheme
    let label: String
    let remote: LuxRemoteController
    let focus: FocusState<String?>.Binding

    @State private var scrubbing = false

    private var isSeekBar: Bool { control.name == "seek_bar" }

    var body: some View {
        let tokens = theme.tokens
        let seek = model.viewModel.seekBar
        let fraction = isSeekBar ? seek.fraction : normalised
        let rightToLeft = model.viewModel.modes.controlBarRightToLeft
        let target = max(44, tokens.lux_token_target_sminimum)
        GeometryReader { proxy in
            ZStack(alignment: rightToLeft ? .trailing : .leading) {
                Capsule().fill(tokens.lux_token_color_stext_sdisabled.luxColor)
                Capsule().fill(tokens.lux_token_color_saccent_splayed.luxColor)
                    .frame(width: max(0, proxy.size.width * fraction))
            }
            .frame(height: max(tokens.lux_token_spacing_smedium, 8))
            .frame(maxWidth: .infinity, maxHeight: .infinity)
            .contentShape(Rectangle())
            .modifier(
                LuxUIScrubGesture(
                    width: proxy.size.width, rightToLeft: rightToLeft,
                    onChange: { drag(to: $0) },
                    onEnd: { finishDrag() }))
        }
        .environment(\.layoutDirection, .leftToRight)
        .frame(minWidth: target)
        .frame(height: target)
        .disabled(!control.enabled)
        .modifier(LuxUISliderRemote(remote: remote, focusable: control.isFocusTarget, seeks: control.takesRemoteSeek))
        .modifier(LuxUIFocusBinding(focus: focus, name: control.isFocusTarget ? control.name : nil))
        .accessibilityElement()
        .accessibilityLabel(label)
        .accessibilityValue(accessibilityValue)
        .accessibilityAdjustableAction { direction in
            switch direction {
            case .increment: step(1)
            case .decrement: step(-1)
            @unknown default: break
            }
        }
        .accessibilityIdentifier("lux.control.\(control.name)")
    }

    private var normalised: Double {
        guard let minimum = control.valueMin, let maximum = control.valueMax, let now = control.valueNow,
              maximum > minimum else { return 0 }
        return max(0, min(1, (now - minimum) / (maximum - minimum)))
    }

    private var accessibilityValue: String {
        if let text = control.valueText {
            return model.messages.string(for: text)
        }
        return "\(Int((isSeekBar ? model.viewModel.seekBar.fraction : normalised) * 100))%"
    }

    private func drag(to position: Double) {
        if isSeekBar {
            model.send(scrubbing ? .scrubMove(fraction: position) : .scrubBegin(fraction: position))
            scrubbing = true
        } else {
            model.send(.setVolume(position))
        }
    }

    private func finishDrag() {
        if isSeekBar, scrubbing {
            model.send(.scrubEnd)
        }
        scrubbing = false
    }

    private func step(_ steps: Int32) {
        model.send(isSeekBar ? .seek(steps: steps) : .volume(steps: steps))
    }
}

struct LuxUIErrorPanel: View {
    let error: LuxUIError
    let model: LuxUIModel
    let theme: LuxUITheme

    var body: some View {
        let tokens = theme.tokens
        VStack(spacing: tokens.lux_token_spacing_ssmall) {
            Text(model.messages.string(for: "error.title")).font(.headline)
            Text(model.messages.string(for: "error.message", args: ["code": .integer(Int64(error.code)), "category": .string("other")]))
                .font(.body)
        }
        .padding(tokens.lux_token_spacing_slarge)
        .foregroundStyle(tokens.lux_token_color_stext_sprimary.luxColor)
        .background(
            tokens.lux_token_color_ssurface_selevated.luxColor,
            in: RoundedRectangle(cornerRadius: tokens.lux_token_radius_smedium))
        .accessibilityElement(children: .combine)
        .accessibilityIdentifier("lux.error")
    }
}

struct LuxUIMenuView: View {
    let model: LuxUIModel
    let theme: LuxUITheme

    var body: some View {
        let tokens = theme.tokens
        let menu = model.viewModel.menu
        VStack(alignment: .leading, spacing: 0) {
            if !menu.path.isEmpty {
                Button(model.messages.string(for: "control.settings")) { model.send(.menuBack) }
                    .accessibilityIdentifier("lux.menu.back")
            }
            ViewThatFits(in: .vertical) {
                choices(menu).fixedSize(horizontal: false, vertical: true)
                ScrollView {
                    choices(menu)
                }
            }
            .id(menu.path)
        }
        .foregroundStyle(tokens.lux_token_color_stext_sprimary.luxColor)
        .background(
            tokens.lux_token_color_ssurface_selevated.luxColor,
            in: RoundedRectangle(cornerRadius: tokens.lux_token_radius_smedium))
        .luxCaptionObstacle()
        .padding(tokens.lux_token_spacing_smedium)
        .accessibilityElement(children: .contain)
        .accessibilityIdentifier("lux.menu")
    }

    private func choices(_ menu: LuxUIMenu) -> some View {
        VStack(alignment: .leading, spacing: 0) {
            ForEach(Array((menu.currentLevel?.children ?? []).enumerated()), id: \.element.id) { index, node in
                Button {
                    model.send(.menuPick(index: Int32(index)))
                } label: {
                    HStack {
                        Text(model.messages.string(for: node.labelKey, args: node.labelArgs))
                            .fixedSize(horizontal: false, vertical: true)
                        Spacer(minLength: 0)
                        if node.selected {
                            Image(systemName: "checkmark").accessibilityHidden(true)
                        }
                    }
                    .padding(theme.tokens.lux_token_spacing_smedium)
                    .contentShape(Rectangle())
                }
                .buttonStyle(.plain)
                .accessibilityAddTraits(node.selected ? .isSelected : [])
                .accessibilityIdentifier("lux.menu.item.\(node.id)")
            }
        }
    }
}

struct LuxUIScrubGesture: ViewModifier {
    let width: CGFloat
    let rightToLeft: Bool
    let onChange: (Double) -> Void
    let onEnd: () -> Void

    func body(content: Content) -> some View {
        #if os(tvOS)
        content
        #else
        content.gesture(
            DragGesture(minimumDistance: 0)
                .onChanged { value in
                    let fraction = max(0, min(1, value.location.x / max(width, 1)))
                    onChange(rightToLeft ? 1 - fraction : fraction)
                }
                .onEnded { _ in
                    onEnd()
                })
        #endif
    }
}

extension LuxUIControl {
    public var isFocusTarget: Bool { visible && enabled && focusable }

    var takesRemoteSeek: Bool { name == "seek_bar" }
}

extension LuxUIDirection {
    #if os(tvOS)
    init(_ direction: MoveCommandDirection) {
        switch direction {
        case .up: self = .up
        case .down: self = .down
        case .left: self = .left
        case .right: self = .right
        @unknown default: self = .down
        }
    }
    #endif
}

struct LuxUIFocusSection: ViewModifier {
    func body(content: Content) -> some View {
        #if os(tvOS)
        content.focusSection()
        #else
        content
        #endif
    }
}

struct LuxUIRemoteCommands: ViewModifier {
    let remote: LuxRemoteController

    func body(content: Content) -> some View {
        #if os(tvOS)
        content
            .onPlayPauseCommand { remote.handle(.playPause) }
            .onExitCommand { remote.handle(.exit) }
        #else
        content
        #endif
    }
}

struct LuxUISliderRemote: ViewModifier {
    let remote: LuxRemoteController
    let focusable: Bool
    let seeks: Bool

    func body(content: Content) -> some View {
        #if os(tvOS)
        content
            .focusable(focusable)
            .onMoveCommand(perform: seekCommand)
            .onTapGesture { remote.handle(.select) }
        #else
        content
        #endif
    }

    #if os(tvOS)
    private var seekCommand: ((MoveCommandDirection) -> Void)? {
        guard seeks else { return nil }
        return { direction in
            if direction == .left || direction == .right {
                remote.handle(.move(LuxUIDirection(direction)))
            }
        }
    }
    #endif
}

struct LuxUITouchSurface: View {
    let model: LuxUIModel
    #if os(iOS)
    @State private var previousTap: LuxUISurfaceTap?
    #endif

    var body: some View {
        #if os(tvOS)
        EmptyView()
        #elseif os(iOS)
        GeometryReader { geometry in
            surface
                .gesture(SpatialTapGesture().onEnded { tap in
                    handleTap(at: tap.location, width: geometry.size.width)
                })
                .accessibilityHidden(true)
        }
        .ignoresSafeArea()
        #else
        surface
            .onTapGesture { model.send(.toggleControls) }
            .accessibilityHidden(true)
            .ignoresSafeArea()
        #endif
    }

    private var surface: some View {
        Color.clear
            .contentShape(Rectangle())
    }

    #if os(iOS)
    private func handleTap(at point: CGPoint, width: CGFloat) {
        let previous = previousTap
        previousTap = nil
        if width > 0, let device,
           let intent = model.doubleTapSeekIntent(fraction: Double(point.x / width), device: device) {
            let tap = LuxUISurfaceTap(point: point, width: width, time: .now)
            if let previous, tap.matches(previous) {
                model.send(intent)
                return
            }
            previousTap = tap
        }
        model.send(.toggleControls)
    }

    private var device: LuxUITouchDevice? {
        switch UIDevice.current.userInterfaceIdiom {
        case .phone: .phone
        case .pad: .tablet
        default: nil
        }
    }
    #endif
}

#if os(iOS)
struct LuxUISurfaceTap {
    let point: CGPoint
    let width: CGFloat
    let time: ContinuousClock.Instant

    func matches(_ previous: Self) -> Bool {
        width == previous.width
            && (point.x < width / 2) == (previous.point.x < previous.width / 2)
            && previous.time.duration(to: time) <= .milliseconds(300)
            && hypot(point.x - previous.point.x, point.y - previous.point.y) <= 48
    }
}
#endif

struct LuxUIRemoteSurface: View {
    let remote: LuxRemoteController

    var body: some View {
        #if os(tvOS)
        Button { remote.handle(.select) } label: { Color.clear }
            .buttonStyle(.plain)
            .onMoveCommand { remote.handle(.move(LuxUIDirection($0))) }
            .accessibilityIdentifier("lux.remote.surface")
        #else
        EmptyView()
        #endif
    }
}

struct LuxUIFocusBinding: ViewModifier {
    let focus: FocusState<String?>.Binding
    let name: String?

    func body(content: Content) -> some View {
        if let name {
            content.focused(focus, equals: name)
        } else {
            content
        }
    }
}
