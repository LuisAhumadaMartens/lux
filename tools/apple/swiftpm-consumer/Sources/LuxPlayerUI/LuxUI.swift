import Foundation
import Lux
import LuxConsumer

public enum LuxUILayout: Sendable, Equatable {
    case desktop
    case mobile
    case tv

    fileprivate var rawValue: UInt32 {
        switch self {
        case .desktop: UInt32(LUX_UI_LAYOUT_DESKTOP)
        case .mobile: UInt32(LUX_UI_LAYOUT_MOBILE)
        case .tv: UInt32(LUX_UI_LAYOUT_TV)
        }
    }
}

public enum LuxUISection: Int, Sendable, CaseIterable {
    case controls
    case menu
    case seekBar
    case focus
    case announcements
    case modes
    case themePalette
    case themeTokens
    case themeIcons
    case themeAnimations
    case themeSurfaces
    case layout
    case progress
    case size
    case themeFonts
    case animation
}

public enum LuxUIPresentation: Sendable, Equatable {
    case inline
    case fullscreen
    case pictureInPicture

    fileprivate var rawValue: UInt32 {
        switch self {
        case .inline: UInt32(LUX_UI_PRESENTATION_INLINE)
        case .fullscreen: UInt32(LUX_UI_PRESENTATION_FULLSCREEN)
        case .pictureInPicture: UInt32(LUX_UI_PRESENTATION_PICTURE_IN_PICTURE)
        }
    }

    fileprivate init?(rawValue: UInt32) {
        switch Int32(truncatingIfNeeded: rawValue) {
        case LUX_UI_PRESENTATION_INLINE: self = .inline
        case LUX_UI_PRESENTATION_FULLSCREEN: self = .fullscreen
        case LUX_UI_PRESENTATION_PICTURE_IN_PICTURE: self = .pictureInPicture
        default: return nil
        }
    }
}

public enum LuxUIGamut: Sendable, Equatable {
    case srgb
    case displayP3
    case rec2020

    fileprivate var rawValue: UInt32 {
        switch self {
        case .srgb: UInt32(LUX_UI_GAMUT_SRGB)
        case .displayP3: UInt32(LUX_UI_GAMUT_DISPLAY_P3)
        case .rec2020: UInt32(LUX_UI_GAMUT_REC2020)
        }
    }
}

public struct LuxUIContexts: Sendable, Equatable {
    public enum Scheme: Sendable, Equatable {
        case dark
        case light
    }

    public enum Density: Sendable, Equatable {
        case desktop
        case phone
        case tablet
        case tv
    }

    public var scheme: Scheme
    public var highContrast: Bool
    public var density: Density
    public var reducedMotion: Bool
    public var highDynamicRange: Bool

    public init(
        scheme: Scheme = .dark,
        highContrast: Bool = false,
        density: Density = .desktop,
        reducedMotion: Bool = false,
        highDynamicRange: Bool = false
    ) {
        self.scheme = scheme
        self.highContrast = highContrast
        self.density = density
        self.reducedMotion = reducedMotion
        self.highDynamicRange = highDynamicRange
    }

    fileprivate var native: lux_ui_contexts {
        var native = lux_ui_contexts()
        native.struct_size = UInt32(MemoryLayout<lux_ui_contexts>.size)
        native.scheme = UInt32(scheme == .light ? LUX_UI_SCHEME_LIGHT : LUX_UI_SCHEME_DARK)
        native.contrast = UInt32(highContrast ? LUX_UI_CONTRAST_HIGH : LUX_UI_CONTRAST_STANDARD)
        switch density {
        case .desktop: native.density = UInt32(LUX_UI_DENSITY_DESKTOP)
        case .phone: native.density = UInt32(LUX_UI_DENSITY_PHONE)
        case .tablet: native.density = UInt32(LUX_UI_DENSITY_TABLET)
        case .tv: native.density = UInt32(LUX_UI_DENSITY_TV)
        }
        native.motion = UInt32(reducedMotion ? LUX_UI_MOTION_REDUCED : LUX_UI_MOTION_FULL)
        native.dynamic_range = UInt32(
            highDynamicRange ? LUX_UI_DYNAMIC_RANGE_HDR : LUX_UI_DYNAMIC_RANGE_SDR)
        return native
    }
}

public enum LuxUIDirection: Sendable, Equatable {
    case up
    case down
    case left
    case right

    fileprivate var argument: Int32 {
        switch self {
        case .up: LUX_UI_DIRECTION_UP
        case .down: LUX_UI_DIRECTION_DOWN
        case .left: LUX_UI_DIRECTION_LEFT
        case .right: LUX_UI_DIRECTION_RIGHT
        }
    }
}

public enum LuxUISlot: Sendable, Equatable {
    case progress
    case leading
    case trailing

    fileprivate var rawValue: UInt32 {
        switch self {
        case .progress: UInt32(LUX_UI_SLOT_PROGRESS)
        case .leading: UInt32(LUX_UI_SLOT_LEADING)
        case .trailing: UInt32(LUX_UI_SLOT_TRAILING)
        }
    }
}

public struct LuxUIIntent: Sendable, Equatable {
    fileprivate let kind: Int32
    fileprivate let argument: Int32
    fileprivate let value: Double

    private init(_ kind: Int32, argument: Int32 = 0, value: Double = 0) {
        self.kind = kind
        self.argument = argument
        self.value = value
    }

    public static let togglePlay = LuxUIIntent(LUX_UI_INTENT_TOGGLE_PLAY)
    public static let play = LuxUIIntent(LUX_UI_INTENT_PLAY)
    public static let pause = LuxUIIntent(LUX_UI_INTENT_PAUSE)
    public static func seek(steps: Int32) -> LuxUIIntent {
        LuxUIIntent(LUX_UI_INTENT_SEEK_STEPS, argument: steps)
    }
    public static func seek(toFraction fraction: Double) -> LuxUIIntent {
        LuxUIIntent(LUX_UI_INTENT_SEEK_TO_FRACTION, value: fraction)
    }
    public static func scrubBegin(fraction: Double) -> LuxUIIntent {
        LuxUIIntent(LUX_UI_INTENT_SCRUB_BEGIN, value: fraction)
    }
    public static func scrubMove(fraction: Double) -> LuxUIIntent {
        LuxUIIntent(LUX_UI_INTENT_SCRUB_MOVE, value: fraction)
    }
    public static let scrubEnd = LuxUIIntent(LUX_UI_INTENT_SCRUB_END)
    public static let scrubCancel = LuxUIIntent(LUX_UI_INTENT_SCRUB_CANCEL)
    public static func setVolume(_ volume: Double) -> LuxUIIntent {
        LuxUIIntent(LUX_UI_INTENT_SET_VOLUME, value: volume)
    }
    public static func volume(steps: Int32) -> LuxUIIntent {
        LuxUIIntent(LUX_UI_INTENT_VOLUME_STEPS, argument: steps)
    }
    public static let toggleMute = LuxUIIntent(LUX_UI_INTENT_TOGGLE_MUTE)
    public static let toggleFullscreen = LuxUIIntent(LUX_UI_INTENT_TOGGLE_FULLSCREEN)
    public static let showControls = LuxUIIntent(LUX_UI_INTENT_SHOW_CONTROLS)
    public static let hideControls = LuxUIIntent(LUX_UI_INTENT_HIDE_CONTROLS)
    public static let toggleControls = LuxUIIntent(LUX_UI_INTENT_TOGGLE_CONTROLS)
    public static let pointerActivity = LuxUIIntent(LUX_UI_INTENT_POINTER_ACTIVITY)
    public static let pointerEntered = LuxUIIntent(LUX_UI_INTENT_POINTER_ENTERED)
    public static let pointerLeft = LuxUIIntent(LUX_UI_INTENT_POINTER_LEFT)
    public static func navigate(_ direction: LuxUIDirection) -> LuxUIIntent {
        LuxUIIntent(LUX_UI_INTENT_NAVIGATE, argument: direction.argument)
    }
    public static let back = LuxUIIntent(LUX_UI_INTENT_BACK)
    public static let activateFocused = LuxUIIntent(LUX_UI_INTENT_ACTIVATE_FOCUSED)
    public static func activate(controlID: Int32) -> LuxUIIntent {
        LuxUIIntent(LUX_UI_INTENT_ACTIVATE, argument: controlID)
    }
    public static func focus(controlID: Int32) -> LuxUIIntent {
        LuxUIIntent(LUX_UI_INTENT_FOCUS_CONTROL, argument: controlID)
    }
    public static func focusTraverse(backward: Bool) -> LuxUIIntent {
        LuxUIIntent(LUX_UI_INTENT_FOCUS_TRAVERSE, argument: backward ? 1 : 0)
    }
    public static let focusChrome = LuxUIIntent(LUX_UI_INTENT_FOCUS_CHROME)
    public static func moveFocus(_ direction: LuxUIDirection) -> LuxUIIntent {
        LuxUIIntent(LUX_UI_INTENT_MOVE_FOCUS, argument: direction.argument)
    }
    public static let openMenu = LuxUIIntent(LUX_UI_INTENT_OPEN_MENU)
    public static func menuNavigate(_ direction: LuxUIDirection) -> LuxUIIntent {
        LuxUIIntent(LUX_UI_INTENT_MENU_NAVIGATE, argument: direction.argument)
    }
    public static let menuBack = LuxUIIntent(LUX_UI_INTENT_MENU_BACK)
    public static let menuActivate = LuxUIIntent(LUX_UI_INTENT_MENU_ACTIVATE)
    public static func menuPick(index: Int32) -> LuxUIIntent {
        LuxUIIntent(LUX_UI_INTENT_MENU_PICK, argument: index)
    }
    public static let skipAd = LuxUIIntent(LUX_UI_INTENT_SKIP_AD)
    public static func activateCustom(controlID: Int32) -> LuxUIIntent {
        LuxUIIntent(LUX_UI_INTENT_ACTIVATE_CUSTOM, argument: controlID)
    }
    public static let passBack = LuxUIIntent(LUX_UI_INTENT_PASS_BACK)
    public static let enterPictureInPicture = LuxUIIntent(LUX_UI_INTENT_ENTER_PIP)
    public static let exitPictureInPicture = LuxUIIntent(LUX_UI_INTENT_EXIT_PIP)
    public static let togglePictureInPicture = LuxUIIntent(LUX_UI_INTENT_TOGGLE_PIP)
    public static let cancelPictureInPicture = LuxUIIntent(LUX_UI_INTENT_CANCEL_PIP)
    public static let appBackgrounded = LuxUIIntent(LUX_UI_INTENT_APP_BACKGROUNDED)
    public static let appForegrounded = LuxUIIntent(LUX_UI_INTENT_APP_FOREGROUNDED)
    public static let toggleCaptions = LuxUIIntent(LUX_UI_INTENT_TOGGLE_CAPTIONS)
    public static let seekToLive = LuxUIIntent(LUX_UI_INTENT_SEEK_TO_LIVE)
    public static let adClickThrough = LuxUIIntent(LUX_UI_INTENT_AD_CLICK_THROUGH)
    public static let cycleTimeMode = LuxUIIntent(LUX_UI_INTENT_CYCLE_TIME_MODE)
}

public enum LuxUIEffect: Sendable, Equatable {
    case requestPresentation(LuxUIPresentation)
    case backToApp
    case customAction(name: String)
    case menuChoice(itemID: String)
    case skipAd
    case setCaptionMirroring(enabled: Bool)
    case adClickThrough
    case adPause
    case adResume
}

public struct LuxUIFrame: Sendable, Equatable {
    public let changedSections: Set<LuxUISection>
    public let nowMicroseconds: Int64
    public let versions: [UInt64]

    public init(changedSections: Set<LuxUISection>, nowMicroseconds: Int64, versions: [UInt64]) {
        self.changedSections = changedSections
        self.nowMicroseconds = nowMicroseconds
        self.versions = versions
    }
}

@MainActor
public final class LuxUI {
    private let player: LuxPlayer
    private var handle: lux_ui_handle = 0
    private var observer: UUID?
    private var continuations: [UUID: AsyncStream<LuxUIFrame>.Continuation] = [:]
    private var frameObservers: [UUID: @MainActor (LuxUIFrame) -> Void] = [:]

    public var frames: AsyncStream<LuxUIFrame> {
        let id = UUID()
        return AsyncStream { continuation in
            guard handle != 0 else {
                continuation.finish()
                return
            }
            continuations[id] = continuation
            continuation.onTermination = { @Sendable [weak self] _ in
                Task { @MainActor [weak self] in
                    self?.continuations[id] = nil
                }
            }
        }
    }

    package func addFrameObserver(_ observer: @escaping @MainActor (LuxUIFrame) -> Void) -> UUID {
        let id = UUID()
        frameObservers[id] = observer
        return id
    }

    package func removeFrameObserver(_ id: UUID) {
        frameObservers[id] = nil
    }

    func setting(for key: String) throws -> String {
        try player.setting(for: key)
    }

    public init(
        player: LuxPlayer, layout: LuxUILayout = .platformDefault,
        rightToLeft: Bool = Locale.current.language.characterDirection == .rightToLeft,
        drawsThemeLayout: Bool = true
    ) throws {
        self.player = player
        var config = lux_ui_config()
        config.struct_size = UInt32(MemoryLayout<lux_ui_config>.size)
        config.layout = layout.rawValue
        config.right_to_left = rightToLeft ? 1 : 0
        config.draws_theme_layout = drawsThemeLayout ? 1 : 0
        try Self.check(lux_ui_create(player.rawHandle, &config, &handle))
        observer = player.addDrainObserver { [weak self] in
            self?.deliverFrame()
        }
    }

    isolated deinit {
        releaseResources()
    }

    public func close() {
        releaseResources()
    }

    private func releaseResources() {
        if let observer {
            player.removeDrainObserver(observer)
            self.observer = nil
        }
        for continuation in continuations.values {
            continuation.finish()
        }
        continuations.removeAll()
        frameObservers.removeAll()
        if handle != 0 {
            _ = lux_ui_destroy(handle)
            handle = 0
        }
    }

    public func dispatch(_ intent: LuxUIIntent) throws {
        var native = lux_ui_intent()
        native.struct_size = UInt32(MemoryLayout<lux_ui_intent>.size)
        native.kind = UInt32(intent.kind)
        native.argument = intent.argument
        native.value = intent.value
        try Self.check(lux_ui_dispatch(handle, &native))
        deliverFrame()
    }

    public func dispatchKey(_ key: String) throws -> Bool {
        let bytes = Array(key.utf8)
        var handled: UInt8 = 0
        try bytes.withUnsafeBufferPointer { buffer in
            let pointer = UnsafeRawPointer(buffer.baseAddress)?.assumingMemoryBound(to: CChar.self)
            try Self.check(lux_ui_dispatch_key(handle, pointer, buffer.count, &handled))
        }
        deliverFrame()
        return handled != 0
    }

    public func notifyPresentation(_ presentation: LuxUIPresentation) throws {
        try Self.check(lux_ui_notify_presentation(handle, presentation.rawValue))
        deliverFrame()
    }

    public func reportPresentationAvailable(_ presentation: LuxUIPresentation, _ available: Bool) throws {
        try Self.check(lux_ui_report_presentation_available(handle, presentation.rawValue, available ? 1 : 0))
        deliverFrame()
    }

    public func reportGamut(_ gamut: LuxUIGamut) throws {
        try Self.check(lux_ui_report_gamut(handle, gamut.rawValue))
        deliverFrame()
    }

    public func reportContexts(_ contexts: LuxUIContexts) throws {
        var native = contexts.native
        try Self.check(lux_ui_report_contexts(handle, &native))
        deliverFrame()
    }

    public func takeFrame() throws -> LuxUIFrame {
        var native = lux_ui_frame()
        native.struct_size = UInt32(MemoryLayout<lux_ui_frame>.size)
        try Self.check(lux_ui_take_frame(handle, &native))
        let changed = Set(
            LuxUISection.allCases.filter { native.changed_sections & (1 << UInt32($0.rawValue)) != 0 }
        )
        let versions = withUnsafeBytes(of: native.section_versions) { buffer in
            Array(buffer.bindMemory(to: UInt64.self))
        }
        return LuxUIFrame(changedSections: changed, nowMicroseconds: native.now_us, versions: versions)
    }

    public func sectionJSON(_ section: LuxUISection) throws -> Data {
        var size = 0
        let first = lux_ui_read_section(handle, UInt32(section.rawValue), nil, &size)
        if first != LUX_STATUS_OK && first != LUX_STATUS_BUFFER_TOO_SMALL {
            try Self.check(first)
        }
        while true {
            var bytes = [CChar](repeating: 0, count: size)
            let status = lux_ui_read_section(handle, UInt32(section.rawValue), &bytes, &size)
            if status == LUX_STATUS_BUFFER_TOO_SMALL {
                continue
            }
            try Self.check(status)
            return Data(bytes.prefix(size).map { UInt8(bitPattern: $0) })
        }
    }

    public func pollEffect() throws -> LuxUIEffect? {
        var native = lux_ui_effect()
        native.struct_size = UInt32(MemoryLayout<lux_ui_effect>.size)
        var textSize = 0
        var available: UInt8 = 0
        let first = lux_ui_poll_effect(handle, &native, nil, &textSize, &available)
        var text = ""
        if first == LUX_STATUS_BUFFER_TOO_SMALL {
            var bytes = [CChar](repeating: 0, count: textSize)
            try Self.check(lux_ui_poll_effect(handle, &native, &bytes, &textSize, &available))
            text = String(decoding: bytes.prefix(textSize).map { UInt8(bitPattern: $0) }, as: UTF8.self)
        } else {
            try Self.check(first)
        }
        guard available != 0 else { return nil }
        switch Int32(truncatingIfNeeded: native.kind) {
        case LUX_UI_EFFECT_REQUEST_PRESENTATION:
            guard let presentation = LuxUIPresentation(rawValue: native.presentation) else { return nil }
            return .requestPresentation(presentation)
        case LUX_UI_EFFECT_BACK_TO_APP: return .backToApp
        case LUX_UI_EFFECT_CUSTOM_ACTION: return .customAction(name: text)
        case LUX_UI_EFFECT_MENU_CHOICE: return .menuChoice(itemID: text)
        case LUX_UI_EFFECT_SKIP_AD: return .skipAd
        case LUX_UI_EFFECT_SET_CAPTION_MIRRORING: return .setCaptionMirroring(enabled: native.enabled != 0)
        case LUX_UI_EFFECT_AD_CLICK_THROUGH: return .adClickThrough
        case LUX_UI_EFFECT_AD_PAUSE: return .adPause
        case LUX_UI_EFFECT_AD_RESUME: return .adResume
        default: return nil
        }
    }

    public var nowMicroseconds: Int64 {
        get throws {
            var now: Int64 = 0
            try Self.check(lux_ui_get_time(handle, &now))
            return now
        }
    }

    @discardableResult
    public func registerControl(
        name: String,
        labelKey: String,
        iconToken: String,
        slot: LuxUISlot
    ) throws -> UInt32 {
        var controlID: UInt32 = 0
        let nameBytes = Array(name.utf8)
        let labelBytes = Array(labelKey.utf8)
        let iconBytes = Array(iconToken.utf8)
        try nameBytes.withUnsafeBufferPointer { name in
            try labelBytes.withUnsafeBufferPointer { label in
                try iconBytes.withUnsafeBufferPointer { icon in
                    try Self.check(
                        lux_ui_register_control(
                            handle,
                            Self.pointer(name), name.count,
                            Self.pointer(label), label.count,
                            Self.pointer(icon), icon.count,
                            slot.rawValue, &controlID))
                }
            }
        }
        deliverFrame()
        return controlID
    }

    public func updateControl(
        name: String,
        visible: Bool? = nil,
        enabled: Bool? = nil,
        pressed: Bool? = nil
    ) throws {
        let nameBytes = Array(name.utf8)
        try nameBytes.withUnsafeBufferPointer { name in
            try Self.check(
                lux_ui_update_control(
                    handle, Self.pointer(name), name.count,
                    Self.triState(visible), Self.triState(enabled), Self.triState(pressed)))
        }
        deliverFrame()
    }

    private func deliverFrame() {
        guard handle != 0, !continuations.isEmpty || !frameObservers.isEmpty,
              let frame = try? takeFrame(), !frame.changedSections.isEmpty else {
            return
        }
        for continuation in continuations.values {
            continuation.yield(frame)
        }
        for observer in frameObservers.values {
            observer(frame)
        }
    }

    private static func pointer(_ buffer: UnsafeBufferPointer<UInt8>) -> UnsafePointer<CChar>? {
        UnsafeRawPointer(buffer.baseAddress)?.assumingMemoryBound(to: CChar.self)
    }

    private static func triState(_ value: Bool?) -> UInt32 {
        switch value {
        case .some(true): UInt32(LUX_UI_TRISTATE_ON)
        case .some(false): UInt32(LUX_UI_TRISTATE_OFF)
        case .none: UInt32(LUX_UI_TRISTATE_UNCHANGED)
        }
    }

    private static func check(_ status: lux_status) throws {
        switch status {
        case LUX_STATUS_OK: return
        case LUX_STATUS_INVALID_ARGUMENT: throw LuxError.invalidArgument
        case LUX_STATUS_INVALID_HANDLE: throw LuxError.invalidHandle
        case LUX_STATUS_UNSUPPORTED: throw LuxError.unsupported
        case LUX_STATUS_BUFFER_TOO_SMALL: throw LuxError.bufferTooSmall
        case LUX_STATUS_WRONG_THREAD: throw LuxError.wrongThread
        default: throw LuxError.unknown(status)
        }
    }
}
