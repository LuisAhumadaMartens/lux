import CoreGraphics
import Foundation
import LuxConsumer
import Observation

enum LuxUITouchDevice: String {
    case phone
    case tablet
}

@MainActor
@Observable
public final class LuxUIModel {
    public private(set) var viewModel = LuxUIViewModel()
    public private(set) var failure: LuxError?
    public internal(set) var controlBarHeight: CGFloat = 0
    public var effectHandler: ((LuxUIEffect) -> Void)?
    @ObservationIgnored weak var presentationHost: (any LuxPresentationHost)?
    @ObservationIgnored private weak var pictureInPicture: LuxPictureInPicture?
    @ObservationIgnored public let messages: LuxUIMessages
    @ObservationIgnored private let ui: LuxUI
    @ObservationIgnored private var observer: UUID?

    public init(ui: LuxUI, messages: LuxUIMessages = LuxUIMessages()) {
        self.ui = ui
        self.messages = messages
        if let frame = try? ui.takeFrame() {
            apply(frame)
        }
        observer = ui.addFrameObserver { [weak self] frame in
            self?.apply(frame)
        }
    }

    isolated deinit {
        if let observer {
            ui.removeFrameObserver(observer)
        }
    }

    public func send(_ intent: LuxUIIntent) {
        do {
            try ui.dispatch(intent)
            failure = nil
        } catch let error as LuxError {
            failure = error
        } catch {
            failure = .unknown(-1)
        }
        drainEffects()
    }

    public func sendKey(_ key: String) -> Bool {
        let handled = (try? ui.dispatchKey(key)) ?? false
        drainEffects()
        return handled
    }

    func doubleTapSeekIntent(fraction: Double, device: LuxUITouchDevice) -> LuxUIIntent? {
        guard (0...1).contains(fraction), !viewModel.menu.open,
              viewModel.modes.error == nil, !viewModel.modes.ad.active,
              (try? ui.setting(for: "ui.double_tap_seek.enabled")) != "false"
        else { return nil }
        let devices = (try? ui.setting(for: "ui.double_tap_seek.devices")) ?? "touch"
        let classes = devices.split(separator: ",")
        guard classes.contains("touch") || classes.contains(Substring(device.rawValue))
        else { return nil }
        return .seek(steps: fraction < 0.5 ? -1 : 1)
    }

    public func notifyPresentation(_ presentation: LuxUIPresentation) {
        try? ui.notifyPresentation(presentation)
        drainEffects()
    }

    public func report(contexts: LuxUIContexts) {
        try? ui.reportContexts(contexts)
        drainEffects()
    }

    public func report(gamut: LuxUIGamut) {
        try? ui.reportGamut(gamut)
        drainEffects()
    }

    public func reportPresentationAvailable(_ presentation: LuxUIPresentation, _ available: Bool) {
        try? ui.reportPresentationAvailable(presentation, available)
        drainEffects()
    }

    public func nowMicroseconds() -> Int64 {
        (try? ui.nowMicroseconds) ?? 0
    }

    private func apply(_ frame: LuxUIFrame) {
        apply(frame, readSection: ui.sectionJSON)
    }

    func apply(_ frame: LuxUIFrame, readSection: (LuxUISection) throws -> Data) {
        let decoder = JSONDecoder()
        var updated = viewModel
        for section in frame.changedSections {
            guard let data = try? readSection(section) else { continue }
            switch section {
            case .controls:
                updated.controls = (try? decoder.decode(LuxUIControls.self, from: data)) ?? updated.controls
            case .menu:
                updated.menu = (try? decoder.decode(LuxUIMenu.self, from: data)) ?? updated.menu
            case .seekBar:
                updated.seekBar = (try? decoder.decode(LuxUISeekBar.self, from: data)) ?? updated.seekBar
            case .focus:
                updated.focus = (try? decoder.decode(LuxUIFocus.self, from: data)) ?? updated.focus
            case .announcements:
                updated.announcements =
                    (try? decoder.decode(LuxUIAnnouncements.self, from: data)) ?? updated.announcements
            case .modes:
                updated.modes = (try? decoder.decode(LuxUIModes.self, from: data)) ?? updated.modes
            case .themeTokens:
                if let section = try? decoder.decode(LuxUIThemeTokensSection.self, from: data) {
                    updated.theme.tokens = section.tokens
                }
            case .themeIcons:
                if let section = try? decoder.decode(LuxUIThemeIconsSection.self, from: data) {
                    updated.theme.icons = section.icons
                    updated.theme.decorations = section.decorations
                }
            case .themeSurfaces:
                if let section = try? decoder.decode(LuxUIThemeSurfacesSection.self, from: data) {
                    updated.theme.surfaces = section.surfaces
                }
            case .layout:
                updated.layout = (try? decoder.decode(LuxUIThemeLayout.self, from: data)) ?? updated.layout
            case .progress:
                updated.progress = (try? decoder.decode(LuxUIProgress.self, from: data)) ?? updated.progress
            case .size:
                updated.size = (try? decoder.decode(LuxUISize.self, from: data)) ?? updated.size
            case .themePalette, .themeAnimations, .themeFonts, .animation:
                break
            }
        }
        if updated != viewModel {
            viewModel = updated
        }
        drainEffects()
    }

    private func drainEffects() {
        while let effect = try? ui.pollEffect() {
            deliver(effect)
        }
    }

    func attach(_ adapter: LuxPictureInPicture) {
        pictureInPicture = adapter
        bindPictureInPicture(adapter)
        reconcilePictureInPictureAfterViewUpdate()
    }

    func detach(_ adapter: LuxPictureInPicture) {
        guard pictureInPicture === adapter else { return }
        pictureInPicture = nil
        adapter.activeDidChange = nil
        adapter.availabilityDidChange = nil
        reconcilePictureInPictureAfterViewUpdate()
    }

    private func reconcilePictureInPictureAfterViewUpdate() {
        Task { @MainActor [weak self] in
            guard let self else { return }
            reportPresentationAvailable(.pictureInPicture, pictureInPicture?.isAvailable == true)
            let wasInPictureInPicture = viewModel.modes.presentation == Self.pictureInPicturePresentation
            let isInPictureInPicture = pictureInPicture?.isActive == true
            if wasInPictureInPicture != isInPictureInPicture {
                notifyPresentation(isInPictureInPicture ? .pictureInPicture : .inline)
            }
        }
    }

    func deliver(_ effect: LuxUIEffect) {
        let ownsPictureInPicture = pictureInPicture != nil
        if let pictureInPicture, perform(effect, with: pictureInPicture) {
            return
        }
        if let presentationHost {
            switch effect {
            case .requestPresentation(let presentation) where presentation != .pictureInPicture:
                let inPictureInPicture = viewModel.modes.presentation == LuxUIModel.pictureInPicturePresentation
                if inPictureInPicture, presentation == .inline, !presentationHost.isFullscreen {
                    break
                }
                presentationHost.present(presentation)
                if !inPictureInPicture || ownsPictureInPicture {
                    return
                }
            case .backToApp where presentationHost.isFullscreen:
                presentationHost.present(.inline)
                return
            default:
                break
            }
        }
        effectHandler?(effect)
    }
}

@MainActor
protocol LuxPresentationHost: AnyObject {
    var isFullscreen: Bool { get }
    func present(_ presentation: LuxUIPresentation)
}
