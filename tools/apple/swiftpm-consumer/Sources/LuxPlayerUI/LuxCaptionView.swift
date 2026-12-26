import LuxConsumer
import UIKit

@MainActor
private final class LuxCaptionCueView: UIView {
    static let margin: CGFloat = 4

    var text: LuxCaptionText? {
        didSet { setNeedsDisplay() }
    }

    override init(frame: CGRect) {
        super.init(frame: frame)
        isOpaque = false
        backgroundColor = .clear
        contentMode = .redraw
    }

    @available(*, unavailable)
    required init?(coder: NSCoder) {
        return nil
    }

    override func draw(_ rect: CGRect) {
        guard let text, let context = UIGraphicsGetCurrentContext() else { return }
        text.draw(in: context, rect: bounds.insetBy(dx: Self.margin, dy: Self.margin))
    }

    func show(_ placement: LuxCaptionPlacement, origin: CGPoint) {
        let box = placement.frame.offsetBy(dx: origin.x, dy: origin.y)
        frame = box.insetBy(dx: -Self.margin, dy: -Self.margin)
        guard let clip = placement.clip else {
            layer.mask = nil
            return
        }
        let visible = clip.offsetBy(dx: origin.x - frame.minX, dy: origin.y - frame.minY)
        let mask = CALayer()
        mask.backgroundColor = UIColor.black.cgColor
        mask.frame = visible
        layer.mask = mask
    }
}

@MainActor
final class LuxCaptionOverlayView: UIView {
    private static let regionScrollDuration = 0.433

    private struct Entry {
        let view: LuxCaptionCueView
        var cue: LuxCaptionDocument.Cue
        var preferences: LuxCaptionDocument.Preferences
    }

    private var entries: [String: Entry] = [:]
    private var regionViews: [String: UIView] = [:]
    private(set) var document: LuxCaptionDocument?
    private(set) var cueFrames: [String: CGRect] = [:]
    private var tokens: DesignTokens.Tokens
    private var laidOutSize = CGSize.zero
    private(set) var context: DesignTokens.Context
    private(set) var overrides: DesignTokens.Overrides
    var bottomInset: CGFloat = 0 {
        didSet {
            if bottomInset != oldValue {
                relayout()
            }
        }
    }

    init(context: DesignTokens.Context, overrides: DesignTokens.Overrides = DesignTokens.Overrides()) {
        self.context = context
        self.overrides = overrides
        tokens = DesignTokens.Tokens(context: context, overrides: overrides)
        super.init(frame: .zero)
        isOpaque = false
        backgroundColor = .clear
        isUserInteractionEnabled = false
        clipsToBounds = true
        layer.zPosition = 1
        accessibilityIdentifier = "lux.captions"
    }

    @available(*, unavailable)
    required init?(coder: NSCoder) {
        return nil
    }

    var regionFrames: [String: CGRect] {
        regionViews.mapValues(\.frame)
    }

    func cueView(for key: String) -> UIView? {
        entries[key]?.view
    }

    func show(_ document: LuxCaptionDocument) {
        self.document = document
        relayout()
    }

    override func layoutSubviews() {
        super.layoutSubviews()
        if bounds.size != laidOutSize {
            relayout()
        }
    }

    func restyle(context: DesignTokens.Context) {
        guard context != self.context else { return }
        self.context = context
        tokens = DesignTokens.Tokens(context: context, overrides: overrides)
        relayout()
    }

    func restyle(overrides: DesignTokens.Overrides) {
        self.overrides = overrides
        tokens = DesignTokens.Tokens(context: context, overrides: overrides)
        relayout()
    }

    private var style: LuxCaptionStyle {
        LuxCaptionStyle(
            fontSize: CGFloat(tokens.lux_token_player_scaptions_sfont_usize),
            text: LuxCaptionColour(tokens.lux_token_player_scaptions_stext),
            window: LuxCaptionColour(tokens.lux_token_player_scaptions_swindow))
    }

    private func relayout() {
        guard let document, bounds.width > 0, bounds.height > 0 else { return }
        laidOutSize = bounds.size
        let preferences = document.preferences
        let cues = preferences.enabled == false ? [] : document.cues
        let style = style
        let safe = LuxCaptionLayout.safeArea(in: bounds, insetPercent: document.safeArea.insetPercent)
        let limit: CGFloat? =
            document.avoidControls && bottomInset > 0 ? bounds.height - bottomInset - safe.minY : nil
        let layout = LuxCaptionLayout(
            area: safe.size,
            controlsLimit: limit,
            lineHeight: style.fontSize * CGFloat(preferences.fontSizeScale ?? 1) * 1.3,
            offsetPercent: preferences.positionOffsetPercent ?? 0)
        var flows: [String: LuxCaptionDocument.RegionFlow] = [:]
        for flow in document.regionFlows {
            flows[flow.key] = flow
        }
        let texts = cues.map {
            LuxCaptionText(cue: $0, preferences: preferences, style: style, frameHeight: bounds.height)
        }
        let sizes = zip(cues, texts).map { cue, text in
            text.size(fitting: layout.maximumSize(of: cue, flow: cue.regionKey.flatMap { flows[$0] }))
        }
        let placements = layout.place(cues, sizes: sizes, flows: document.regionFlows)
        var next: [String: Entry] = [:]
        var frames: [String: CGRect] = [:]
        var shifts: [String: CGVector] = [:]
        for ((cue, text), placement) in zip(zip(cues, texts), placements) {
            let existing = entries[cue.key]
            let view = existing?.view ?? LuxCaptionCueView()
            if existing?.cue != cue || existing?.preferences != preferences || view.text?.style != style
                || view.bounds.size
                    != placement.frame.insetBy(dx: -LuxCaptionCueView.margin, dy: -LuxCaptionCueView.margin).size
            {
                view.text = text
            }
            let scrolls = cue.regionKey.flatMap { flows[$0] }?.scroll == true && existing != nil
            if scrolls {
                UIView.animate(withDuration: Self.regionScrollDuration, delay: 0, options: .curveLinear) {
                    view.show(placement, origin: safe.origin)
                }
            } else {
                view.show(placement, origin: safe.origin)
            }
            if view.superview !== self {
                addSubview(view)
            }
            if existing == nil, cue.fadeInUs > 0 {
                view.alpha = 0
                UIView.animate(withDuration: Double(cue.fadeInUs) / 1_000_000) {
                    view.alpha = 1
                }
            }
            bringSubviewToFront(view)
            next[cue.key] = Entry(view: view, cue: cue, preferences: preferences)
            let visible = placement.clip.map { placement.frame.intersection($0) } ?? placement.frame
            frames[cue.key] = visible.isNull ? .zero : visible.offsetBy(dx: safe.minX, dy: safe.minY)
            if let key = cue.regionKey, placement.regionShift != .zero {
                shifts[key] = placement.regionShift
            }
        }
        for (key, entry) in entries where next[key] == nil {
            entry.view.removeFromSuperview()
        }
        entries = next
        cueFrames = frames
        showRegions(
            preferences.enabled == false ? [] : document.regionBackgrounds,
            preferences: preferences, safe: safe, shifts: shifts)
    }

    private func showRegions(
        _ backgrounds: [LuxCaptionDocument.RegionBackground],
        preferences: LuxCaptionDocument.Preferences,
        safe: CGRect,
        shifts: [String: CGVector]
    ) {
        var next: [String: UIView] = [:]
        for background in backgrounds {
            guard let authored = LuxCaptionColour(hex: background.colour) else { continue }
            var colour = authored
            if let chosen = preferences.windowColor.flatMap(LuxCaptionColour.init(hex:)) {
                colour = chosen.withAlpha(authored.alpha)
            }
            if let opacity = preferences.windowOpacity {
                colour.alpha = opacity
            }
            let view = regionViews[background.key] ?? UIView()
            let shift = shifts[background.key] ?? .zero
            view.backgroundColor = UIColor(cgColor: colour.color)
            view.frame = CGRect(
                x: safe.minX + safe.width * CGFloat(background.x / 100) + shift.dx,
                y: safe.minY + safe.height * CGFloat(background.y / 100) + shift.dy,
                width: safe.width * CGFloat(background.width / 100),
                height: safe.height * CGFloat(background.height / 100))
            insertSubview(view, at: 0)
            next[background.key] = view
        }
        for (key, view) in regionViews where next[key] == nil {
            view.removeFromSuperview()
        }
        regionViews = next
    }
}

@MainActor
private final class LuxCaptionTickTarget {
    weak var driver: LuxCaptionDriver?

    init(_ driver: LuxCaptionDriver) {
        self.driver = driver
    }

    @objc func tick() {
        driver?.refresh()
    }
}

@MainActor
final class LuxCaptionDriver {
    private let player: LuxPlayer
    private weak var host: UIView?
    private(set) var overlay: LuxCaptionOverlayView?
    private var observer: UUID?
    private var link: CADisplayLink?
    private var paintedVersion: UInt64?
    var bottomInset: CGFloat = 0 {
        didSet { overlay?.bottomInset = bottomInset }
    }
    var overrides = DesignTokens.Overrides() {
        didSet { overlay?.restyle(overrides: overrides) }
    }
    var suspended = false {
        didSet { overlay?.isHidden = suspended }
    }

    init(player: LuxPlayer, host: UIView) {
        self.player = player
        self.host = host
        observer = player.addDrainObserver { [weak self] in
            self?.followTrackList()
        }
        followTrackList()
    }

    isolated deinit {
        invalidate()
    }

    var isPolling: Bool {
        link != nil
    }

    var isPaused: Bool {
        link?.isPaused ?? true
    }

    func windowChanged() {
        link?.isPaused = host?.window == nil
    }

    func invalidate() {
        if let observer {
            player.removeDrainObserver(observer)
            self.observer = nil
        }
        stop()
    }

    private func followTrackList() {
        guard observer != nil else { return }
        if (try? player.textTrackCount) ?? 0 > 0 {
            start()
        } else {
            stop()
        }
    }

    func refresh() {
        guard let host else { return }
        do {
            guard try player.hasShowingCaptionTrack else {
                clear()
                return
            }
            let frame = try player.takeCaptionFrame()
            guard frame.showing > 0 else {
                clear()
                return
            }
            let overlay = overlay ?? makeOverlay(in: host)
            if overlay.frame != host.bounds {
                overlay.frame = host.bounds
            }
            overlay.restyle(context: context(for: host))
            guard frame.version != paintedVersion else { return }
            overlay.show(try LuxCaptionDocument.decode(player.readCaptionFrame()))
            paintedVersion = frame.version
        } catch LuxError.invalidHandle {
            stop()
        } catch {
            clear()
        }
    }

    private func start() {
        guard link == nil else { return }
        let link = CADisplayLink(target: LuxCaptionTickTarget(self), selector: #selector(LuxCaptionTickTarget.tick))
        link.preferredFrameRateRange = CAFrameRateRange(minimum: 15, maximum: 30, preferred: 30)
        link.add(to: .main, forMode: .common)
        link.isPaused = host?.window == nil
        self.link = link
        refresh()
    }

    private func stop() {
        link?.invalidate()
        link = nil
        clear()
    }

    private func clear() {
        overlay?.removeFromSuperview()
        overlay = nil
        paintedVersion = nil
    }

    private func makeOverlay(in host: UIView) -> LuxCaptionOverlayView {
        let view = LuxCaptionOverlayView(context: context(for: host), overrides: overrides)
        view.bottomInset = bottomInset
        view.frame = host.bounds
        view.autoresizingMask = [.flexibleWidth, .flexibleHeight]
        view.isHidden = suspended
        host.addSubview(view)
        overlay = view
        paintedVersion = nil
        return view
    }

    private func context(for host: UIView) -> DesignTokens.Context {
        let density: DesignTokens.Density =
            switch host.traitCollection.userInterfaceIdiom {
            case .tv: .tv
            case .pad: .tablet
            case .mac: .desktop
            default: .phone
            }
        return DesignTokens.Context(
            scheme: .dark,
            contrast: host.traitCollection.accessibilityContrast == .high ? .high : .normal,
            density: density,
            motion: UIAccessibility.isReduceMotionEnabled ? .reduced : .full,
            dynamicRange: .sdr)
    }
}
