import SwiftUI

struct LuxUIThemedControls: View {
    let model: LuxUIModel
    let icons: LuxUIIcons?
    let theme: LuxUITheme
    let remote: LuxRemoteController
    let focus: FocusState<String?>.Binding
    let title: String?

    var body: some View {
        Color.clear
            .allowsHitTesting(false)
            .overlay {
                regions
            }
            .modifier(LuxUIFocusSection())
            .accessibilityElement(children: .contain)
            .accessibilityIdentifier("lux.controls")
            .environment(\.layoutDirection, model.viewModel.modes.controlBarRightToLeft ? .rightToLeft : .leftToRight)
    }

    private var regions: some View {
        let layout = model.viewModel.layout
        return ZStack {
            if let top = layout.region("top") {
                region(top)
                    .frame(maxHeight: .infinity, alignment: .top)
            }
            if let centre = layout.region("centre") {
                region(centre)
            }
            VStack(spacing: 0) {
                adBand
                if let bottom = layout.region("bottom") {
                    region(bottom)
                }
                if let edge = layout.region("edge") {
                    region(edge, flush: true)
                }
            }
            .onGeometryChange(for: CGFloat.self) { proxy in
                proxy.size.height
            } action: { height in
                model.controlBarHeight = height
            }
            .onDisappear {
                model.controlBarHeight = 0
            }
            .frame(maxHeight: .infinity, alignment: .bottom)
        }
    }

    private func visible(_ names: [String]) -> [LuxUIControl] {
        names.compactMap { model.viewModel.control(named: $0) }.filter(\.visible)
    }

    @ViewBuilder
    private var adBand: some View {
        let controls = visible(model.viewModel.layout.adBand)
        if !controls.isEmpty {
            HStack(spacing: theme.spacingMedium) {
                Spacer(minLength: 0)
                controlViews(controls)
            }
            .padding(theme.spacingMedium)
        }
    }

    private func region(_ region: LuxUILayoutRegion, flush: Bool = false) -> some View {
        let surface = region.surface.flatMap { model.viewModel.theme.surfaces[$0] }
        return VStack(spacing: flush ? 0 : theme.spacingSmall) {
            ForEach(Array(region.rows.enumerated()), id: \.offset) { entry in
                row(entry.element)
            }
        }
        .padding(flush ? 0 : theme.spacingMedium)
        .frame(maxWidth: region.region == "centre" ? nil : .infinity)
        .background(surface.flatMap { theme.surfaceFill($0) } ?? .clear)
        .overlay(alignment: .top) {
            if let name = surface?.decoration, let drawing = model.viewModel.theme.decorations[name] {
                LuxUIThemeDrawingView(
                    drawing: drawing, currentColor: theme.mediaForeground.cgColor ?? CGColor(gray: 1, alpha: 1),
                    tokens: model.viewModel.theme, stretches: true)
                    .frame(height: drawing.viewBox.height)
                    .allowsHitTesting(false)
            }
        }
    }

    private func row(_ items: [LuxUILayoutItem]) -> some View {
        VStack(spacing: theme.spacingSmall) {
            ForEach(Array((LuxUIPlatform.isTelevision ? items.progressLines : [items]).enumerated()), id: \.offset) {
                line($0.element)
            }
        }
    }

    private func line(_ items: [LuxUILayoutItem]) -> some View {
        ViewThatFits(in: .horizontal) {
            HStack(spacing: theme.spacingMedium) {
                ForEach(Array(items.enumerated()), id: \.offset) { entry in
                    view(for: entry.element, among: items)
                }
            }
            wrapped(items)
        }
        .frame(maxWidth: items.contains { $0.grow } ? .infinity : nil)
    }

    private func wrapped(_ items: [LuxUILayoutItem]) -> some View {
        let progress = items.filter { $0.item == "progress" }
        let slots = visible(items.filter { $0.item == "slot" }.flatMap(\.controls))
        let times = items.filter { $0.item == "time_primary" || $0.item == "time_secondary" }
        let titles = items.filter { $0.item == "title" }
        return VStack(spacing: theme.spacingSmall) {
            ForEach(Array(titles.enumerated()), id: \.offset) { entry in
                view(for: entry.element, among: items)
            }
            ForEach(Array(progress.enumerated()), id: \.offset) { entry in
                view(for: entry.element, among: items)
            }
            if !times.isEmpty {
                ViewThatFits(in: .horizontal) {
                    HStack(spacing: theme.spacingMedium) {
                        timeViews(times, among: items)
                    }
                    VStack(spacing: theme.spacingSmall) {
                        timeViews(times, among: items)
                    }
                }
            }
            if !slots.isEmpty {
                ViewThatFits(in: .horizontal) {
                    HStack(spacing: theme.spacingMedium) {
                        controlViews(slots)
                    }
                    LazyVGrid(
                        columns: Array(repeating: GridItem(.flexible(), spacing: theme.spacingMedium), count: 2),
                        spacing: theme.spacingMedium
                    ) {
                        controlViews(slots)
                    }
                }
            }
        }
    }

    private func timeViews(_ times: [LuxUILayoutItem], among items: [LuxUILayoutItem]) -> some View {
        ForEach(Array(times.enumerated()), id: \.offset) { entry in
            view(for: entry.element, among: items)
        }
    }

    @ViewBuilder
    private func view(for item: LuxUILayoutItem, among items: [LuxUILayoutItem]) -> some View {
        switch item.item {
        case "slot":
            let controls = visible(item.controls)
            if item.grow {
                HStack(spacing: theme.spacingMedium) {
                    controlViews(controls)
                }
                .frame(maxWidth: .infinity, alignment: .leading)
            } else {
                controlViews(controls)
            }
        case "progress":
            ForEach(visible(item.controls)) { track in
                control(track)
                    .frame(minWidth: items.count > 1 ? theme.targetMinimum * 3 : nil, maxWidth: .infinity)
            }
        case "spacer":
            if item.grow {
                Spacer(minLength: 0)
            } else {
                Color.clear.frame(width: theme.spacingSmall, height: 0)
            }
        case "time_primary", "time_secondary":
            if showsTime {
                LuxUITimeView(
                    model: model, theme: theme, side: model.viewModel.layout.timeSide(for: item.item),
                    combined: model.viewModel.layout.combinesTime)
            }
        case "title":
            if let title {
                Text(title)
                    .lineLimit(1)
                    .luxFont(theme, title: true)
                    .foregroundStyle(theme.mediaForeground)
                    .accessibilityIdentifier("lux.title")
            }
        default:
            EmptyView()
        }
    }

    private var showsTime: Bool {
        !model.viewModel.modes.ad.active && model.viewModel.control(named: "seek_bar")?.visible == true
    }

    private func control(_ control: LuxUIControl) -> some View {
        LuxUIControlView(
            control: control, model: model, icons: icons, theme: theme, remote: remote, focus: focus)
    }

    private func controlViews(_ controls: [LuxUIControl]) -> some View {
        ForEach(controls) { control in
            self.control(control)
        }
    }
}
