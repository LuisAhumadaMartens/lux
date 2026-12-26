import Lux
import Foundation
import QuartzCore

private final class NotificationReference: @unchecked Sendable {
    private let lock = NSLock()
    private weak var player: LuxPlayer?

    func attach(_ player: LuxPlayer) {
        lock.lock()
        self.player = player
        lock.unlock()
    }

    func scheduleDrain() {
        lock.lock()
        let player = self.player
        lock.unlock()
        Task { @MainActor [weak player] in
            player?.drainEvents()
        }
    }
}

private final class NotificationRegistry: @unchecked Sendable {
    static let shared = NotificationRegistry()

    private let lock = NSLock()
    private var nextID: UInt = 1
    private var references: [UInt: NotificationReference] = [:]

    func register(
        _ reference: NotificationReference
    ) -> (id: UInt, userData: UnsafeMutableRawPointer) {
        lock.lock()
        while nextID == 0 || references[nextID] != nil {
            nextID &+= 1
        }
        let id = nextID
        nextID &+= 1
        references[id] = reference
        lock.unlock()
        return (id, UnsafeMutableRawPointer(bitPattern: id)!)
    }

    func remove(_ id: UInt) {
        lock.lock()
        references[id] = nil
        lock.unlock()
    }

    func scheduleDrain(_ userData: UnsafeMutableRawPointer?) {
        guard let userData else { return }
        let id = UInt(bitPattern: userData)
        lock.lock()
        let reference = references[id]
        lock.unlock()
        reference?.scheduleDrain()
    }
}

public enum LuxError: Error, Sendable, Equatable {
    case invalidArgument
    case invalidHandle
    case unsupported
    case bufferTooSmall
    case wrongThread
    case unknown(Int32)
}

public struct LuxMediaError: Error, Sendable, Equatable {
    public let code: UInt32
    public let message: String

    public init(code: UInt32, message: String) {
        self.code = code
        self.message = message
    }
}

public enum LuxPlayErrorReason: Sendable, Equatable {
    case notAllowed
    case notSupported
    case aborted
    case unknown(UInt32)

    fileprivate init(rawValue: UInt32) {
        switch rawValue {
        case 1: self = .notAllowed
        case 2: self = .notSupported
        case 3: self = .aborted
        default: self = .unknown(rawValue)
        }
    }
}

public struct LuxPlayError: Error, Sendable, Equatable {
    public let reason: LuxPlayErrorReason
    public let mediaError: LuxMediaError?

    public init(reason: LuxPlayErrorReason, mediaError: LuxMediaError? = nil) {
        self.reason = reason
        self.mediaError = mediaError
    }
}

public enum LuxPreload: Sendable, Equatable {
    case none
    case metadata
    case auto
    case unknown(UInt32)

    fileprivate var rawValue: UInt32? {
        switch self {
        case .none: 0
        case .metadata: 1
        case .auto: 2
        case .unknown: nil
        }
    }

    fileprivate init(rawValue: UInt32) {
        switch rawValue {
        case 0: self = .none
        case 1: self = .metadata
        case 2: self = .auto
        default: self = .unknown(rawValue)
        }
    }
}

public enum LuxCanPlayTypeResult: Sendable, Equatable {
    case none
    case maybe
    case probably
    case unknown(UInt32)

    fileprivate init(rawValue: UInt32) {
        switch rawValue {
        case 0: self = .none
        case 1: self = .maybe
        case 2: self = .probably
        default: self = .unknown(rawValue)
        }
    }
}

public struct LuxTimeRange: Sendable, Equatable {
    public let start: Double
    public let end: Double

    public init(start: Double, end: Double) {
        self.start = start
        self.end = end
    }
}

public struct LuxStitchedAdBreak: Sendable, Equatable {
    public let id: String
    public let start: Double
    public let duration: Double
    public let skipControlOffset: Double?
    public let skipControlDuration: Double?
    public let restrictSkip: Bool
    public let restrictJump: Bool

    public init(
        id: String,
        start: Double,
        duration: Double,
        skipControlOffset: Double? = nil,
        skipControlDuration: Double? = nil,
        restrictSkip: Bool = false,
        restrictJump: Bool = false
    ) {
        self.id = id
        self.start = start
        self.duration = duration
        self.skipControlOffset = skipControlOffset
        self.skipControlDuration = skipControlDuration
        self.restrictSkip = restrictSkip
        self.restrictJump = restrictJump
    }
}

public struct LuxServerGuidedAdBreak: Sendable, Equatable {
    public let id: String
    public let contentStart: Double
    public let duration: Double
    public let resumeOffset: Double?
    public let skipControlOffset: Double?
    public let skipControlDuration: Double?
    public let restrictSkip: Bool
    public let restrictJump: Bool

    public init(
        id: String,
        contentStart: Double,
        duration: Double,
        resumeOffset: Double? = nil,
        skipControlOffset: Double? = nil,
        skipControlDuration: Double? = nil,
        restrictSkip: Bool = false,
        restrictJump: Bool = false
    ) {
        self.id = id
        self.contentStart = contentStart
        self.duration = duration
        self.resumeOffset = resumeOffset
        self.skipControlOffset = skipControlOffset
        self.skipControlDuration = skipControlDuration
        self.restrictSkip = restrictSkip
        self.restrictJump = restrictJump
    }
}

public struct LuxClientSideAdBreak: Sendable, Equatable {
    public let id: String
    public let contentStart: Double

    public init(id: String, contentStart: Double) {
        self.id = id
        self.contentStart = contentStart
    }
}

public struct LuxAdBreak: Sendable, Equatable {
    public let id: String
    public let start: Double
    public let end: Double
    public let contentStart: Double
    public let contentResume: Double
    public let skipControlOffset: Double?
    public let skipControlDuration: Double?
    public let restrictSkip: Bool
    public let restrictJump: Bool

    public init(
        id: String,
        start: Double,
        end: Double,
        contentStart: Double,
        contentResume: Double,
        skipControlOffset: Double? = nil,
        skipControlDuration: Double? = nil,
        restrictSkip: Bool = false,
        restrictJump: Bool = false
    ) {
        self.id = id
        self.start = start
        self.end = end
        self.contentStart = contentStart
        self.contentResume = contentResume
        self.skipControlOffset = skipControlOffset
        self.skipControlDuration = skipControlDuration
        self.restrictSkip = restrictSkip
        self.restrictJump = restrictJump
    }
}

public enum LuxAdRestrictionKind: Sendable, Equatable {
    case seek
    case playbackRate
    case unknown(UInt32)

    init(rawValue: UInt32) {
        switch rawValue {
        case UInt32(LUX_AD_RESTRICTION_SEEK): self = .seek
        case UInt32(LUX_AD_RESTRICTION_PLAYBACK_RATE): self = .playbackRate
        default: self = .unknown(rawValue)
        }
    }
}

public struct LuxAdRestriction: Sendable, Equatable {
    public let kind: LuxAdRestrictionKind
    public let breakId: String
    public let requested: Double

    public init(kind: LuxAdRestrictionKind, breakId: String, requested: Double) {
        self.kind = kind
        self.breakId = breakId
        self.requested = requested
    }
}

public enum LuxTimedMetadataKind: Sendable, Equatable {
    case emsg
    case id3
    case unknown(UInt32)

    init(rawValue: UInt32) {
        switch rawValue {
        case UInt32(LUX_TIMED_METADATA_EMSG): self = .emsg
        case UInt32(LUX_TIMED_METADATA_ID3): self = .id3
        default: self = .unknown(rawValue)
        }
    }
}

public struct LuxTimedMetadata: Sendable, Equatable {
    public let kind: LuxTimedMetadataKind
    public let scheme: String
    public let value: String
    public let id: UInt32
    public let startTime: Double
    public let duration: Double
    public let payload: [UInt8]

    public init(
        kind: LuxTimedMetadataKind,
        scheme: String,
        value: String,
        id: UInt32,
        startTime: Double,
        duration: Double,
        payload: [UInt8]
    ) {
        self.kind = kind
        self.scheme = scheme
        self.value = value
        self.id = id
        self.startTime = startTime
        self.duration = duration
        self.payload = payload
    }
}

public enum LuxEvent: Sendable, Equatable {
    case loadStart(sequence: UInt64, currentTime: Double, duration: Double)
    case progress(sequence: UInt64, currentTime: Double, duration: Double)
    case suspend(sequence: UInt64, currentTime: Double, duration: Double)
    case abort(sequence: UInt64, currentTime: Double, duration: Double)
    case error(sequence: UInt64, currentTime: Double, duration: Double)
    case emptied(sequence: UInt64, currentTime: Double, duration: Double)
    case stalled(sequence: UInt64, currentTime: Double, duration: Double)
    case loadedMetadata(sequence: UInt64, currentTime: Double, duration: Double)
    case loadedData(sequence: UInt64, currentTime: Double, duration: Double)
    case canPlay(sequence: UInt64, currentTime: Double, duration: Double)
    case canPlayThrough(sequence: UInt64, currentTime: Double, duration: Double)
    case playing(sequence: UInt64, currentTime: Double, duration: Double)
    case waiting(sequence: UInt64, currentTime: Double, duration: Double)
    case seeking(sequence: UInt64, currentTime: Double, duration: Double)
    case seeked(sequence: UInt64, currentTime: Double, duration: Double)
    case ended(sequence: UInt64, currentTime: Double, duration: Double)
    case durationChange(sequence: UInt64, currentTime: Double, duration: Double)
    case timeUpdate(sequence: UInt64, currentTime: Double, duration: Double)
    case play(sequence: UInt64, currentTime: Double, duration: Double)
    case pause(sequence: UInt64, currentTime: Double, duration: Double)
    case rateChange(sequence: UInt64, currentTime: Double, duration: Double)
    case resize(sequence: UInt64, currentTime: Double, duration: Double)
    case volumeChange(sequence: UInt64, currentTime: Double, duration: Double)
    case warning(sequence: UInt64, currentTime: Double, duration: Double)
    case liveEdgeChange(sequence: UInt64, currentTime: Double, duration: Double)
    case audioTrackAdd(sequence: UInt64, currentTime: Double, duration: Double)
    case audioTrackRemove(sequence: UInt64, currentTime: Double, duration: Double)
    case audioTracksChange(sequence: UInt64, currentTime: Double, duration: Double)
    case videoTrackAdd(sequence: UInt64, currentTime: Double, duration: Double)
    case videoTrackRemove(sequence: UInt64, currentTime: Double, duration: Double)
    case videoTracksChange(sequence: UInt64, currentTime: Double, duration: Double)
    case textTrackAdd(sequence: UInt64, currentTime: Double, duration: Double)
    case textTrackRemove(sequence: UInt64, currentTime: Double, duration: Double)
    case textTracksChange(sequence: UInt64, currentTime: Double, duration: Double)
    case keyStatusChange(sequence: UInt64, currentTime: Double, duration: Double)
    case drmSessionUpdate(sequence: UInt64, currentTime: Double, duration: Double)
}

@MainActor
public final class LuxPlayer {
    private var handle: lux_handle = 0
    private let notification = NotificationReference()
    private var notificationID: UInt?
    private var eventContinuations: [UUID: AsyncStream<LuxEvent>.Continuation] = [:]
    private var restrictionContinuations: [UUID: AsyncStream<LuxAdRestriction>.Continuation] = [:]
    private var metadataContinuations: [UUID: AsyncStream<LuxTimedMetadata>.Continuation] = [:]
    private var drainObservers: [UUID: @MainActor () -> Void] = [:]
    private var nextPlayRequest: UInt64 = 1
    private var playContinuations: [UInt64: CheckedContinuation<Void, any Error>] = [:]
    private var nextLoadRequest: UInt64 = 1
    private var pendingLoad: (request: UInt64, continuation: CheckedContinuation<Void, any Error>)?
    private static let networkIdle: UInt32 = 1
    private static let pumpInterval = Duration.milliseconds(8)
    private var pump: Task<Void, Never>?
    private var videoOutput: CALayer?
    private var observedState: LuxPlayerState?

    public var state: LuxPlayerState {
        if let observedState {
            return observedState
        }
        let state = LuxPlayerState()
        observedState = state
        refreshState()
        return state
    }

    func refreshState() {
        guard handle != 0 else { return }
        observedState?.refresh(from: self)
        if handle == 0 {
            observedState?.refresh(from: nil)
        }
    }

    package var rawHandle: lux_handle { handle }

    package func addDrainObserver(_ observer: @escaping @MainActor () -> Void) -> UUID {
        let id = UUID()
        drainObservers[id] = observer
        return id
    }

    package func removeDrainObserver(_ id: UUID) {
        drainObservers[id] = nil
    }

    public var events: AsyncStream<LuxEvent> {
        let id = UUID()
        return AsyncStream { continuation in
            guard handle != 0 else {
                continuation.finish()
                return
            }
            eventContinuations[id] = continuation
            continuation.onTermination = { @Sendable [weak self] _ in
                Task { @MainActor [weak self] in
                    self?.eventContinuations[id] = nil
                }
            }
        }
    }

    public var adRestrictions: AsyncStream<LuxAdRestriction> {
        let id = UUID()
        return AsyncStream { continuation in
            guard handle != 0 else {
                continuation.finish()
                return
            }
            if restrictionContinuations.isEmpty {
                guard lux_player_set_ad_restrictions_enabled(handle, 1) == LUX_STATUS_OK else {
                    continuation.finish()
                    return
                }
            }
            restrictionContinuations[id] = continuation
            continuation.onTermination = { @Sendable [weak self] _ in
                Task { @MainActor [weak self] in
                    self?.removeRestrictionContinuation(id)
                }
            }
        }
    }

    private func removeRestrictionContinuation(_ id: UUID) {
        guard restrictionContinuations.removeValue(forKey: id) != nil,
              restrictionContinuations.isEmpty,
              handle != 0 else {
            return
        }
        _ = lux_player_set_ad_restrictions_enabled(handle, 0)
    }

    public var timedMetadata: AsyncStream<LuxTimedMetadata> {
        let id = UUID()
        return AsyncStream { continuation in
            guard handle != 0 else {
                continuation.finish()
                return
            }
            if metadataContinuations.isEmpty {
                guard lux_player_set_timed_metadata_enabled(handle, 1) == LUX_STATUS_OK else {
                    continuation.finish()
                    return
                }
            }
            metadataContinuations[id] = continuation
            continuation.onTermination = { @Sendable [weak self] _ in
                Task { @MainActor [weak self] in
                    self?.removeMetadataContinuation(id)
                }
            }
        }
    }

    private func removeMetadataContinuation(_ id: UUID) {
        guard metadataContinuations.removeValue(forKey: id) != nil,
              metadataContinuations.isEmpty,
              handle != 0 else {
            return
        }
        _ = lux_player_set_timed_metadata_enabled(handle, 0)
    }

    public init() throws {
        try create(httpTransport: nil)
    }

    public init(httpTransport: any LuxHTTPTransport) throws {
        try create(httpTransport: HTTPTransportBridge(transport: httpTransport))
    }

    private func create(httpTransport: HTTPTransportBridge?) throws {
        var config = lux_player_config()
        config.struct_size = UInt32(MemoryLayout<lux_player_config>.size)
        config.notify = luxNotify
        let registration = NotificationRegistry.shared.register(notification)
        notificationID = registration.id
        config.user_data = registration.userData
        do {
            if let httpTransport {
                let retained = Unmanaged.passRetained(httpTransport)
                var table = httpTransport.table()
                let status = withUnsafePointer(to: &table) { table in
                    config.http_transport = table
                    return lux_player_create(&config, &handle)
                }
                if status != LUX_STATUS_OK {
                    retained.release()
                }
                try Self.check(status)
            } else {
                try Self.check(lux_player_create(&config, &handle))
            }
        } catch {
            NotificationRegistry.shared.remove(registration.id)
            notificationID = nil
            throw error
        }
        notification.attach(self)
    }

    deinit {
        for continuation in eventContinuations.values {
            continuation.finish()
        }
        for continuation in restrictionContinuations.values {
            continuation.finish()
        }
        for continuation in metadataContinuations.values {
            continuation.finish()
        }
        for continuation in playContinuations.values {
            continuation.resume(throwing: LuxPlayError(reason: .aborted))
        }
        pendingLoad?.continuation.resume(throwing: Self.abortedLoad)
        pump?.cancel()
        if handle != 0 {
            let status = lux_player_destroy(handle)
            if status == LUX_STATUS_WRONG_THREAD {
                let handle = self.handle
                Task { @MainActor in
                    _ = lux_player_destroy(handle)
                }
            }
        }
        if let notificationID {
            NotificationRegistry.shared.remove(notificationID)
        }
    }

    public func close() throws {
        guard handle != 0 else { return }
        if !playContinuations.isEmpty {
            deliverQueuedEntries(discardEvents: true)
        }
        settlePendingLoad()
        try Self.check(lux_player_destroy(handle))
        handle = 0
        pump?.cancel()
        pump = nil
        videoOutput = nil
        if let notificationID {
            NotificationRegistry.shared.remove(notificationID)
            self.notificationID = nil
        }
        for continuation in eventContinuations.values {
            continuation.finish()
        }
        eventContinuations.removeAll()
        for continuation in restrictionContinuations.values {
            continuation.finish()
        }
        restrictionContinuations.removeAll()
        for continuation in metadataContinuations.values {
            continuation.finish()
        }
        metadataContinuations.removeAll()
        failPendingPlays(with: LuxPlayError(reason: .aborted))
        abortPendingLoad()
        observedState?.refresh(from: nil)
    }

    public var source: String {
        get throws {
            var size = 0
            let first = lux_player_get_source(handle, nil, &size)
            if first != LUX_STATUS_OK && first != LUX_STATUS_BUFFER_TOO_SMALL {
                try Self.check(first)
            }
            var bytes = [CChar](repeating: 0, count: size)
            try Self.check(lux_player_get_source(handle, &bytes, &size))
            return String(decoding: bytes.map { UInt8(bitPattern: $0) }, as: UTF8.self)
        }
    }

    public func setSource(_ source: String) throws {
        try settlePlaysBeforeLoad()
        settlePendingLoad()
        let bytes = Array(source.utf8)
        try bytes.withUnsafeBufferPointer { buffer in
            try Self.check(lux_player_set_source(handle, buffer.baseAddress, buffer.count))
        }
        abortPendingLoad()
        startPump()
        refreshState()
    }

    public func load() throws {
        try settlePlaysBeforeLoad()
        settlePendingLoad()
        try Self.check(lux_player_load(handle))
        abortPendingLoad()
        startPump()
        refreshState()
    }

    public func setVideoOutput(_ layer: CALayer?) throws {
        videoOutput = nil
        try Self.check(lux_player_set_video_output(handle, layer.map { Unmanaged.passUnretained($0).toOpaque() }))
        videoOutput = layer
    }

    package func detachVideoOutput(_ layer: CALayer) {
        if videoOutput === layer {
            try? setVideoOutput(nil)
        }
    }

    public func registerTheme(
        _ bundle: Data,
        digest: String? = nil,
        allowDowngrade: Bool = false,
        allowPublisherChange: Bool = false
    ) throws -> LuxThemeReport {
        var flags: UInt32 = 0
        if allowDowngrade {
            flags |= UInt32(LUX_THEME_REGISTRATION_ALLOW_DOWNGRADE)
        }
        if allowPublisherChange {
            flags |= UInt32(LUX_THEME_REGISTRATION_ALLOW_PUBLISHER_CHANGE)
        }
        let status = bundle.withUnsafeBytes { bytes in
            (digest ?? "").withCString { text in
                var registration = lux_theme_registration()
                registration.struct_size = UInt32(MemoryLayout<lux_theme_registration>.size)
                registration.flags = flags
                registration.bundle = bytes.bindMemory(to: UInt8.self).baseAddress
                registration.bundle_size = bytes.count
                registration.expected_digest = digest == nil ? nil : text
                registration.expected_digest_size = digest?.utf8.count ?? 0
                var registered: UInt8 = 0
                return lux_theme_register(handle, &registration, &registered)
            }
        }
        if status != LUX_STATUS_UNSUPPORTED {
            try Self.check(status)
        }
        guard let report = try themeReport else {
            throw LuxError.unsupported
        }
        return report
    }

    public var themeReport: LuxThemeReport? {
        get throws {
            var size = 0
            let first = lux_theme_read_report(handle, nil, &size)
            if first == LUX_STATUS_UNSUPPORTED {
                return nil
            }
            if first != LUX_STATUS_BUFFER_TOO_SMALL {
                try Self.check(first)
            }
            if size == 0 {
                return nil
            }
            var bytes = [CChar](repeating: 0, count: size)
            try Self.check(lux_theme_read_report(handle, &bytes, &size))
            let json = Data(bytes.prefix(size).map { UInt8(bitPattern: $0) })
            return try JSONDecoder().decode(LuxThemeReport.self, from: json)
        }
    }

    private func startPump() {
        guard pump == nil, handle != 0 else { return }
        pump = Task { [weak self] in
            while !Task.isCancelled {
                try? await Task.sleep(for: Self.pumpInterval)
                guard !Task.isCancelled, let self, self.handle != 0 else { return }
                self.drainEvents()
            }
        }
    }

    public func load(_ source: String) async throws {
        let request = nextLoadRequest
        nextLoadRequest &+= 1
        try await withTaskCancellationHandler {
            try await withCheckedThrowingContinuation { (continuation: CheckedContinuation<Void, any Error>) in
                if Task.isCancelled {
                    continuation.resume(throwing: CancellationError())
                    return
                }
                do {
                    try setSource(source)
                    pendingLoad = (request, continuation)
                    settlePendingLoad()
                } catch {
                    continuation.resume(throwing: error)
                }
            }
        } onCancel: {
            Task { @MainActor [weak self] in
                self?.finishLoad(request, with: .failure(CancellationError()))
            }
        }
    }

    private nonisolated static var abortedLoad: LuxMediaError {
        LuxMediaError(code: 1, message: "The load was aborted before the media metadata arrived")
    }

    private func settlePendingLoad() {
        guard let request = pendingLoad?.request else { return }
        do {
            if try readyState > 0 {
                finishLoad(request, with: .success(()))
            } else if let failure = try mediaError() {
                finishLoad(request, with: .failure(failure))
            } else if try preload == .none, try networkState == Self.networkIdle {
                finishLoad(request, with: .success(()))
            }
        } catch {
            finishLoad(request, with: .failure(error))
        }
    }

    private func abortPendingLoad() {
        guard let request = pendingLoad?.request else { return }
        finishLoad(request, with: .failure(Self.abortedLoad))
    }

    private func finishLoad(_ request: UInt64, with result: Result<Void, any Error>) {
        guard let pending = pendingLoad, pending.request == request else { return }
        pendingLoad = nil
        pending.continuation.resume(with: result)
    }

    private func startupFailureAfterMetadata() throws -> LuxPlayError? {
        guard let cause = try mediaError(), try readyState > 0 else { return nil }
        return LuxPlayError(reason: .notSupported, mediaError: cause)
    }

    private func settlePlaysBeforeLoad() throws {
        if !playContinuations.isEmpty, try startupFailureAfterMetadata() != nil {
            deliverQueuedEntries(discardEvents: true)
        }
    }

    public func play() async throws {
        let request = nextPlayRequest
        nextPlayRequest &+= 1
        do {
            try await withTaskCancellationHandler {
                try await withCheckedThrowingContinuation { (continuation: CheckedContinuation<Void, any Error>) in
                    if Task.isCancelled {
                        continuation.resume(throwing: CancellationError())
                        return
                    }
                    do {
                        if let failure = try startupFailureAfterMetadata() {
                            throw failure
                        }
                        try Self.check(lux_player_play_with_id(handle, request))
                        playContinuations[request] = continuation
                        refreshState()
                    } catch {
                        continuation.resume(throwing: error)
                    }
                }
            } onCancel: {
                Task { @MainActor [weak self] in
                    self?.finishPlay(request, with: .failure(CancellationError()))
                }
            }
        } catch let error as LuxPlayError where error.reason == .aborted && Task.isCancelled {
            throw CancellationError()
        }
    }

    private func finishPlay(_ request: UInt64, with result: Result<Void, any Error>) {
        playContinuations.removeValue(forKey: request)?.resume(with: result)
    }

    private func failPendingPlays(with error: any Error) {
        let pending = playContinuations.values
        playContinuations.removeAll()
        for continuation in pending {
            continuation.resume(throwing: error)
        }
    }

    public func pause() throws {
        try Self.check(lux_player_pause(handle))
        refreshState()
    }

    public func fastSeek(to value: Double) throws {
        try Self.check(lux_player_fast_seek(handle, value))
        refreshState()
    }

    public func canPlayType(_ mediaType: String) throws -> LuxCanPlayTypeResult {
        var result: UInt32 = 0
        try mediaType.withCString { buffer in
            try Self.check(lux_player_can_play_type(handle, buffer, mediaType.utf8.count, &result))
        }
        return LuxCanPlayTypeResult(rawValue: result)
    }

    public var isPaused: Bool {
        get throws {
            var value: UInt8 = 0
            try Self.check(lux_player_get_paused(handle, &value))
            return value != 0
        }
    }

    public var hasEnded: Bool {
        get throws {
            var value: UInt8 = 0
            try Self.check(lux_player_get_ended(handle, &value))
            return value != 0
        }
    }

    public var autoplay: Bool {
        get throws {
            var value: UInt8 = 0
            try Self.check(lux_player_get_autoplay(handle, &value))
            return value != 0
        }
    }

    public func setAutoplay(_ value: Bool) throws {
        try Self.check(lux_player_set_autoplay(handle, value ? 1 : 0))
        refreshState()
    }

    public var loop: Bool {
        get throws {
            var value: UInt8 = 0
            try Self.check(lux_player_get_loop(handle, &value))
            return value != 0
        }
    }

    public func setLoop(_ value: Bool) throws {
        try Self.check(lux_player_set_loop(handle, value ? 1 : 0))
        refreshState()
    }

    public var duration: Double {
        get throws {
            var value = 0.0
            try Self.check(lux_player_get_duration(handle, &value))
            return value
        }
    }

    public var startDate: Date? {
        get throws {
            var milliseconds: Int64 = 0
            var available: UInt8 = 0
            try Self.check(lux_player_get_start_date(handle, &milliseconds, &available))
            return Self.date(milliseconds: milliseconds, available: available)
        }
    }

    public func date(at seconds: Double) throws -> Date? {
        var milliseconds: Int64 = 0
        var available: UInt8 = 0
        try Self.check(lux_player_date_at(handle, seconds, &milliseconds, &available))
        return Self.date(milliseconds: milliseconds, available: available)
    }

    public var isAtLiveEdge: Bool {
        get throws {
            var value: UInt8 = 0
            try Self.check(lux_player_is_at_live_edge(handle, &value))
            return value != 0
        }
    }

    public var liveLatency: Double? {
        get throws {
            var seconds = 0.0
            var available: UInt8 = 0
            try Self.check(lux_player_get_live_latency(handle, &seconds, &available))
            return available == 0 ? nil : seconds
        }
    }

    public var targetLatency: Double? {
        get throws {
            var seconds = 0.0
            var available: UInt8 = 0
            try Self.check(lux_player_get_target_latency(handle, &seconds, &available))
            return available == 0 ? nil : seconds
        }
    }

    @discardableResult
    public func seekToLive() throws -> Bool {
        var seeked: UInt8 = 0
        try Self.check(lux_player_seek_to_live(handle, &seeked))
        refreshState()
        return seeked != 0
    }

    public var contentTime: Double {
        get throws {
            var seconds = 0.0
            try Self.check(lux_player_get_content_time(handle, &seconds))
            return seconds
        }
    }

    public func seekToContentTime(_ seconds: Double) throws -> Bool {
        var seeked: UInt8 = 0
        try Self.check(lux_player_seek_to_content_time(handle, seconds, &seeked))
        refreshState()
        return seeked != 0
    }

    public var adBreaks: [LuxAdBreak] {
        get throws {
            var count = 0
            try Self.check(lux_player_ad_break_count(handle, &count))
            var breaks: [LuxAdBreak] = []
            breaks.reserveCapacity(count)
            for index in 0..<count {
                var record = Self.emptyAdBreak()
                var size = 0
                let first = lux_player_ad_break_at(handle, index, &record, nil, &size)
                if first != LUX_STATUS_OK && first != LUX_STATUS_BUFFER_TOO_SMALL {
                    try Self.check(first)
                }
                var bytes = [CChar](repeating: 0, count: size)
                try Self.check(lux_player_ad_break_at(handle, index, &record, &bytes, &size))
                breaks.append(Self.adBreak(record, bytes))
            }
            return breaks
        }
    }

    public var currentAdBreak: LuxAdBreak? {
        get throws {
            var record = Self.emptyAdBreak()
            var size = 0
            var available: UInt8 = 0
            let first = lux_player_get_current_ad_break(handle, &record, nil, &size, &available)
            if first != LUX_STATUS_OK && first != LUX_STATUS_BUFFER_TOO_SMALL {
                try Self.check(first)
            }
            if available == 0 {
                return nil
            }
            var bytes = [CChar](repeating: 0, count: size)
            try Self.check(lux_player_get_current_ad_break(handle, &record, &bytes, &size, &available))
            return available == 0 ? nil : Self.adBreak(record, bytes)
        }
    }

    public var currentAdBreakTime: Double {
        get throws {
            var seconds = 0.0
            try Self.check(lux_player_get_current_ad_break_time(handle, &seconds))
            return seconds
        }
    }

    @discardableResult
    public func setStitchedAdBreaks(_ breaks: [LuxStitchedAdBreak]) throws -> Bool {
        var records: [lux_stitched_ad_break] = []
        var ids: [CChar] = []
        records.reserveCapacity(breaks.count)
        for adBreak in breaks {
            let bytes = Array(adBreak.id.utf8)
            guard let size = UInt32(exactly: bytes.count) else {
                throw LuxError.invalidArgument
            }
            var record = lux_stitched_ad_break()
            record.struct_size = UInt32(MemoryLayout<lux_stitched_ad_break>.size)
            record.id_size = size
            record.start = adBreak.start
            record.duration = adBreak.duration
            if let offset = adBreak.skipControlOffset {
                record.skip_control_offset = offset
                record.has_skip_control_offset = 1
            }
            if let duration = adBreak.skipControlDuration {
                record.skip_control_duration = duration
                record.has_skip_control_duration = 1
            }
            record.restrict_skip = adBreak.restrictSkip ? 1 : 0
            record.restrict_jump = adBreak.restrictJump ? 1 : 0
            records.append(record)
            ids.append(contentsOf: bytes.map { CChar(bitPattern: $0) })
        }
        var accepted: UInt8 = 0
        try records.withUnsafeBufferPointer { recordBuffer in
            try ids.withUnsafeBufferPointer { idBuffer in
                try Self.check(lux_player_set_stitched_ad_breaks(
                    handle, recordBuffer.baseAddress, recordBuffer.count,
                    idBuffer.baseAddress, idBuffer.count, &accepted))
            }
        }
        refreshState()
        return accepted != 0
    }

    public func setServerGuidedAdBreaks(_ breaks: [LuxServerGuidedAdBreak]) throws -> Bool {
        var records: [lux_server_guided_ad_break] = []
        var ids: [CChar] = []
        records.reserveCapacity(breaks.count)
        for adBreak in breaks {
            let bytes = Array(adBreak.id.utf8)
            guard let size = UInt32(exactly: bytes.count) else {
                throw LuxError.invalidArgument
            }
            var record = lux_server_guided_ad_break()
            record.struct_size = UInt32(MemoryLayout<lux_server_guided_ad_break>.size)
            record.id_size = size
            record.content_start = adBreak.contentStart
            record.duration = adBreak.duration
            if let offset = adBreak.resumeOffset {
                record.resume_offset = offset
                record.has_resume_offset = 1
            }
            if let offset = adBreak.skipControlOffset {
                record.skip_control_offset = offset
                record.has_skip_control_offset = 1
            }
            if let duration = adBreak.skipControlDuration {
                record.skip_control_duration = duration
                record.has_skip_control_duration = 1
            }
            record.restrict_skip = adBreak.restrictSkip ? 1 : 0
            record.restrict_jump = adBreak.restrictJump ? 1 : 0
            records.append(record)
            ids.append(contentsOf: bytes.map { CChar(bitPattern: $0) })
        }
        var accepted: UInt8 = 0
        try records.withUnsafeBufferPointer { recordBuffer in
            try ids.withUnsafeBufferPointer { idBuffer in
                try Self.check(lux_player_set_server_guided_ad_breaks(
                    handle, recordBuffer.baseAddress, recordBuffer.count,
                    idBuffer.baseAddress, idBuffer.count, &accepted))
            }
        }
        refreshState()
        return accepted != 0
    }

    public func setClientSideAdBreaks(_ breaks: [LuxClientSideAdBreak]) throws -> Bool {
        var records: [lux_client_side_ad_break] = []
        var ids: [CChar] = []
        records.reserveCapacity(breaks.count)
        for adBreak in breaks {
            let bytes = Array(adBreak.id.utf8)
            guard let size = UInt32(exactly: bytes.count) else {
                throw LuxError.invalidArgument
            }
            var record = lux_client_side_ad_break()
            record.struct_size = UInt32(MemoryLayout<lux_client_side_ad_break>.size)
            record.id_size = size
            record.content_start = adBreak.contentStart
            records.append(record)
            ids.append(contentsOf: bytes.map { CChar(bitPattern: $0) })
        }
        var accepted: UInt8 = 0
        try records.withUnsafeBufferPointer { recordBuffer in
            try ids.withUnsafeBufferPointer { idBuffer in
                try Self.check(lux_player_set_client_side_ad_breaks(
                    handle, recordBuffer.baseAddress, recordBuffer.count,
                    idBuffer.baseAddress, idBuffer.count, &accepted))
            }
        }
        refreshState()
        return accepted != 0
    }

    public func reportClientSideAdBreak(_ id: String, at time: Double) throws -> Bool {
        let bytes = Array(id.utf8).map { CChar(bitPattern: $0) }
        var accepted: UInt8 = 0
        try bytes.withUnsafeBufferPointer { buffer in
            try Self.check(lux_player_report_client_side_ad_break(
                handle, buffer.baseAddress, buffer.count, time, &accepted))
        }
        refreshState()
        return accepted != 0
    }

    public func endClientSideAdBreak() throws {
        try Self.check(lux_player_end_client_side_ad_break(handle))
        refreshState()
    }

    private static func emptyAdBreak() -> lux_ad_break {
        var record = lux_ad_break()
        record.struct_size = UInt32(MemoryLayout<lux_ad_break>.size)
        return record
    }

    private static func adBreak(_ record: lux_ad_break, _ id: [CChar]) -> LuxAdBreak {
        LuxAdBreak(
            id: String(decoding: id.map { UInt8(bitPattern: $0) }, as: UTF8.self),
            start: record.start,
            end: record.end,
            contentStart: record.content_start,
            contentResume: record.content_resume,
            skipControlOffset: record.has_skip_control_offset == 0 ? nil : record.skip_control_offset,
            skipControlDuration: record.has_skip_control_duration == 0 ? nil : record.skip_control_duration,
            restrictSkip: record.restrict_skip != 0,
            restrictJump: record.restrict_jump != 0)
    }

    public var canSkipAdBreak: Bool {
        get throws {
            var value: UInt8 = 0
            try Self.check(lux_player_can_skip_ad_break(handle, &value))
            return value != 0
        }
    }

    @discardableResult
    public func skipAdBreak() throws -> Bool {
        var skipped: UInt8 = 0
        try Self.check(lux_player_skip_ad_break(handle, &skipped))
        refreshState()
        return skipped != 0
    }

    private static func date(milliseconds: Int64, available: UInt8) -> Date? {
        available == 0 ? nil : Date(timeIntervalSince1970: Double(milliseconds) / 1000.0)
    }

    public var preload: LuxPreload {
        get throws {
            var value: UInt32 = 0
            try Self.check(lux_player_get_preload(handle, &value))
            return LuxPreload(rawValue: value)
        }
    }

    public func setPreload(_ value: LuxPreload) throws {
        guard let rawValue = value.rawValue else {
            throw LuxError.invalidArgument
        }
        try Self.check(lux_player_set_preload(handle, rawValue))
        refreshState()
    }

    public var defaultPlaybackRate: Double {
        get throws {
            var value = 0.0
            try Self.check(lux_player_get_default_playback_rate(handle, &value))
            return value
        }
    }

    public func setDefaultPlaybackRate(_ value: Double) throws {
        try Self.check(lux_player_set_default_playback_rate(handle, value))
        refreshState()
    }

    public var preservesPitch: Bool {
        get throws {
            var value: UInt8 = 0
            try Self.check(lux_player_get_preserves_pitch(handle, &value))
            return value != 0
        }
    }

    public func setPreservesPitch(_ value: Bool) throws {
        try Self.check(lux_player_set_preserves_pitch(handle, value ? 1 : 0))
        refreshState()
    }

    public var buffered: [LuxTimeRange] {
        get throws {
            try timeRanges(kind: UInt32(LUX_TIME_RANGES_BUFFERED))
        }
    }

    public var seekable: [LuxTimeRange] {
        get throws {
            try timeRanges(kind: UInt32(LUX_TIME_RANGES_SEEKABLE))
        }
    }

    public var currentTime: Double {
        get throws {
            var value = 0.0
            try Self.check(lux_player_get_current_time(handle, &value))
            return value
        }
    }

    public func setCurrentTime(_ value: Double) throws {
        try Self.check(lux_player_set_current_time(handle, value))
        refreshState()
    }

    public var isSeeking: Bool {
        get throws {
            var value: UInt8 = 0
            try Self.check(lux_player_get_seeking(handle, &value))
            return value != 0
        }
    }

    public var volume: Double {
        get throws {
            var value = 0.0
            try Self.check(lux_player_get_volume(handle, &value))
            return value
        }
    }

    public func setVolume(_ value: Double) throws {
        try Self.check(lux_player_set_volume(handle, value))
        refreshState()
    }

    public var isMuted: Bool {
        get throws {
            var value: UInt8 = 0
            try Self.check(lux_player_get_muted(handle, &value))
            return value != 0
        }
    }

    public func setMuted(_ value: Bool) throws {
        try Self.check(lux_player_set_muted(handle, value ? 1 : 0))
        refreshState()
    }

    public var playbackRate: Double {
        get throws {
            var value = 0.0
            try Self.check(lux_player_get_playback_rate(handle, &value))
            return value
        }
    }

    public func setPlaybackRate(_ value: Double) throws {
        try Self.check(lux_player_set_playback_rate(handle, value))
        refreshState()
    }

    public var readyState: UInt32 {
        get throws {
            var value: UInt32 = 0
            try Self.check(lux_player_get_ready_state(handle, &value))
            return value
        }
    }

    public var networkState: UInt32 {
        get throws {
            var value: UInt32 = 0
            try Self.check(lux_player_get_network_state(handle, &value))
            return value
        }
    }

    public func setting(for key: String) throws -> String {
        let keyBytes = Array(key.utf8)
        return try keyBytes.withUnsafeBufferPointer { keyBuffer in
            var size = 0
            let first = lux_settings_get(handle, keyBuffer.baseAddress, keyBuffer.count, nil, &size)
            if first != LUX_STATUS_OK && first != LUX_STATUS_BUFFER_TOO_SMALL {
                try Self.check(first)
            }
            var bytes = [CChar](repeating: 0, count: size)
            try Self.check(lux_settings_get(handle, keyBuffer.baseAddress, keyBuffer.count, &bytes, &size))
            return String(decoding: bytes.map { UInt8(bitPattern: $0) }, as: UTF8.self)
        }
    }

    public func setSetting(_ value: String, for key: String) throws {
        let keyBytes = Array(key.utf8)
        let valueBytes = Array(value.utf8)
        try keyBytes.withUnsafeBufferPointer { keyBuffer in
            try valueBytes.withUnsafeBufferPointer { valueBuffer in
                try Self.check(lux_settings_set(handle, keyBuffer.baseAddress, keyBuffer.count, valueBuffer.baseAddress, valueBuffer.count))
            }
        }
        refreshState()
    }

    public func setAppSetting(_ value: String, for key: String) throws {
        let keyBytes = Array(key.utf8)
        let valueBytes = Array(value.utf8)
        try keyBytes.withUnsafeBufferPointer { keyBuffer in
            try valueBytes.withUnsafeBufferPointer { valueBuffer in
                try Self.check(lux_settings_set_app(handle, keyBuffer.baseAddress, keyBuffer.count, valueBuffer.baseAddress, valueBuffer.count))
            }
        }
        refreshState()
    }

    public func resetUserSetting(for key: String) throws {
        let keyBytes = Array(key.utf8)
        try keyBytes.withUnsafeBufferPointer { keyBuffer in
            try Self.check(lux_settings_reset_user(handle, keyBuffer.baseAddress, keyBuffer.count))
        }
        refreshState()
    }

    public func mediaError() throws -> LuxMediaError? {
        var info = lux_error_info()
        info.struct_size = UInt32(MemoryLayout<lux_error_info>.size)
        var size = 0
        let first = lux_player_get_error(handle, &info, nil, &size)
        if first != LUX_STATUS_OK && first != LUX_STATUS_BUFFER_TOO_SMALL {
            try Self.check(first)
        }
        if info.code == 0 {
            return nil
        }
        var bytes = [CChar](repeating: 0, count: size)
        try Self.check(lux_player_get_error(handle, &info, &bytes, &size))
        return LuxMediaError(code: info.code, message: String(decoding: bytes.map { UInt8(bitPattern: $0) }, as: UTF8.self))
    }

    public func drainEvents() {
        deliverQueuedEntries()
        settlePendingLoad()
        deliverAdRestrictions()
        deliverTimedMetadata()
        for observer in drainObservers.values {
            observer()
        }
    }

    private func deliverQueuedEntries(discardEvents: Bool = false) {
        var delivered = false
        var entry = lux_queue_entry()
        entry.struct_size = UInt32(MemoryLayout<lux_queue_entry>.size)
        while true {
            var available: UInt8 = 0
            var size = 0
            var detail: [CChar] = []
            var status = lux_player_poll_entry_with_detail(handle, &entry, nil, &size, &available)
            if status == LUX_STATUS_BUFFER_TOO_SMALL {
                detail = [CChar](repeating: 0, count: size)
                status = lux_player_poll_entry_with_detail(handle, &entry, &detail, &size, &available)
            }
            guard status == LUX_STATUS_OK, available != 0 else {
                if delivered {
                    refreshState()
                }
                return
            }
            delivered = true
            if entry.kind == UInt32(LUX_QUEUE_PLAY_RESULT) {
                if entry.play_result == UInt32(LUX_PLAY_OK) {
                    finishPlay(entry.request_id, with: .success(()))
                } else {
                    finishPlay(entry.request_id, with: .failure(Self.playError(entry.play_result, detail: detail)))
                }
            } else {
                if entry.event.type == UInt32(LUX_EVENT_ERROR), !playContinuations.isEmpty {
                    do {
                        if let failure = try startupFailureAfterMetadata() {
                            failPendingPlays(with: failure)
                        }
                    } catch {
                        failPendingPlays(with: error)
                    }
                }
                guard !discardEvents, let mapped = Self.map(entry.event) else { continue }
                for continuation in eventContinuations.values {
                    continuation.yield(mapped)
                }
            }
        }
    }

    private static func playError(_ result: UInt32, detail: [CChar]) -> LuxPlayError {
        let data = Data(detail.map { UInt8(bitPattern: $0) })
        guard let object = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
              let code = object["mediaCode"] as? NSNumber,
              let message = object["message"] as? String else {
            return LuxPlayError(reason: .init(rawValue: result))
        }
        return LuxPlayError(
            reason: .init(rawValue: result),
            mediaError: LuxMediaError(code: code.uint32Value, message: message))
    }

    private func deliverAdRestrictions() {
        guard !restrictionContinuations.isEmpty else {
            return
        }
        while true {
            var record = lux_ad_restriction()
            record.struct_size = UInt32(MemoryLayout<lux_ad_restriction>.size)
            var size = 0
            var available: UInt8 = 0
            let first = lux_player_poll_ad_restriction(handle, &record, nil, &size, &available)
            guard first == LUX_STATUS_OK || first == LUX_STATUS_BUFFER_TOO_SMALL,
                  available != 0 else {
                return
            }
            var bytes = [CChar](repeating: 0, count: size)
            if first == LUX_STATUS_BUFFER_TOO_SMALL {
                guard lux_player_poll_ad_restriction(handle, &record, &bytes, &size, &available) == LUX_STATUS_OK,
                      available != 0 else {
                    return
                }
            }
            let restriction = LuxAdRestriction(
                kind: LuxAdRestrictionKind(rawValue: record.kind),
                breakId: String(decoding: bytes.prefix(size).map { UInt8(bitPattern: $0) }, as: UTF8.self),
                requested: record.requested)
            for continuation in restrictionContinuations.values {
                continuation.yield(restriction)
            }
        }
    }

    private func deliverTimedMetadata() {
        guard !metadataContinuations.isEmpty else {
            return
        }
        while true {
            var record = lux_timed_metadata()
            record.struct_size = UInt32(MemoryLayout<lux_timed_metadata>.size)
            var size = 0
            var available: UInt8 = 0
            let first = lux_player_poll_timed_metadata(handle, &record, nil, &size, &available)
            guard first == LUX_STATUS_OK || first == LUX_STATUS_BUFFER_TOO_SMALL,
                  available != 0 else {
                return
            }
            var bytes = [UInt8](repeating: 0, count: size)
            if first == LUX_STATUS_BUFFER_TOO_SMALL {
                guard lux_player_poll_timed_metadata(handle, &record, &bytes, &size, &available) == LUX_STATUS_OK,
                      available != 0 else {
                    return
                }
            }
            let schemeEnd = Int(record.scheme_size)
            let valueEnd = schemeEnd + Int(record.value_size)
            let payloadEnd = valueEnd + Int(record.payload_size)
            guard payloadEnd <= bytes.count else {
                return
            }
            let metadata = LuxTimedMetadata(
                kind: LuxTimedMetadataKind(rawValue: record.kind),
                scheme: String(decoding: bytes[0..<schemeEnd], as: UTF8.self),
                value: String(decoding: bytes[schemeEnd..<valueEnd], as: UTF8.self),
                id: record.id,
                startTime: record.start_time,
                duration: record.duration,
                payload: Array(bytes[valueEnd..<payloadEnd]))
            for continuation in metadataContinuations.values {
                continuation.yield(metadata)
            }
        }
    }

    private func timeRanges(kind: UInt32) throws -> [LuxTimeRange] {
        var count = 0
        try Self.check(lux_player_get_time_ranges(handle, kind, &count))
        var ranges: [LuxTimeRange] = []
        ranges.reserveCapacity(count)
        for index in 0..<count {
            var start = 0.0
            var end = 0.0
            try Self.check(lux_player_get_time_range(handle, kind, index, &start, &end))
            ranges.append(LuxTimeRange(start: start, end: end))
        }
        return ranges
    }

    static func check(_ status: lux_status) throws {
        switch status {
        case LUX_STATUS_OK:
            return
        case LUX_STATUS_INVALID_ARGUMENT:
            throw LuxError.invalidArgument
        case LUX_STATUS_INVALID_HANDLE:
            throw LuxError.invalidHandle
        case LUX_STATUS_UNSUPPORTED:
            throw LuxError.unsupported
        case LUX_STATUS_BUFFER_TOO_SMALL:
            throw LuxError.bufferTooSmall
        case LUX_STATUS_WRONG_THREAD:
            throw LuxError.wrongThread
        default:
            throw LuxError.unknown(status)
        }
    }

    private static func map(_ event: lux_event) -> LuxEvent? {
        switch Int32(event.type) {
        case LUX_EVENT_LOADSTART: .loadStart(sequence: event.sequence, currentTime: event.current_time, duration: event.duration)
        case LUX_EVENT_PROGRESS: .progress(sequence: event.sequence, currentTime: event.current_time, duration: event.duration)
        case LUX_EVENT_SUSPEND: .suspend(sequence: event.sequence, currentTime: event.current_time, duration: event.duration)
        case LUX_EVENT_ABORT: .abort(sequence: event.sequence, currentTime: event.current_time, duration: event.duration)
        case LUX_EVENT_ERROR: .error(sequence: event.sequence, currentTime: event.current_time, duration: event.duration)
        case LUX_EVENT_EMPTIED: .emptied(sequence: event.sequence, currentTime: event.current_time, duration: event.duration)
        case LUX_EVENT_STALLED: .stalled(sequence: event.sequence, currentTime: event.current_time, duration: event.duration)
        case LUX_EVENT_LOADEDMETADATA: .loadedMetadata(sequence: event.sequence, currentTime: event.current_time, duration: event.duration)
        case LUX_EVENT_LOADEDDATA: .loadedData(sequence: event.sequence, currentTime: event.current_time, duration: event.duration)
        case LUX_EVENT_CANPLAY: .canPlay(sequence: event.sequence, currentTime: event.current_time, duration: event.duration)
        case LUX_EVENT_CANPLAYTHROUGH: .canPlayThrough(sequence: event.sequence, currentTime: event.current_time, duration: event.duration)
        case LUX_EVENT_PLAYING: .playing(sequence: event.sequence, currentTime: event.current_time, duration: event.duration)
        case LUX_EVENT_WAITING: .waiting(sequence: event.sequence, currentTime: event.current_time, duration: event.duration)
        case LUX_EVENT_SEEKING: .seeking(sequence: event.sequence, currentTime: event.current_time, duration: event.duration)
        case LUX_EVENT_SEEKED: .seeked(sequence: event.sequence, currentTime: event.current_time, duration: event.duration)
        case LUX_EVENT_ENDED: .ended(sequence: event.sequence, currentTime: event.current_time, duration: event.duration)
        case LUX_EVENT_DURATIONCHANGE: .durationChange(sequence: event.sequence, currentTime: event.current_time, duration: event.duration)
        case LUX_EVENT_TIMEUPDATE: .timeUpdate(sequence: event.sequence, currentTime: event.current_time, duration: event.duration)
        case LUX_EVENT_PLAY: .play(sequence: event.sequence, currentTime: event.current_time, duration: event.duration)
        case LUX_EVENT_PAUSE: .pause(sequence: event.sequence, currentTime: event.current_time, duration: event.duration)
        case LUX_EVENT_RATECHANGE: .rateChange(sequence: event.sequence, currentTime: event.current_time, duration: event.duration)
        case LUX_EVENT_RESIZE: .resize(sequence: event.sequence, currentTime: event.current_time, duration: event.duration)
        case LUX_EVENT_VOLUMECHANGE: .volumeChange(sequence: event.sequence, currentTime: event.current_time, duration: event.duration)
        case LUX_EVENT_WARNING: .warning(sequence: event.sequence, currentTime: event.current_time, duration: event.duration)
        case LUX_EVENT_LIVEEDGECHANGE: .liveEdgeChange(sequence: event.sequence, currentTime: event.current_time, duration: event.duration)
        case LUX_EVENT_AUDIOTRACKADD: .audioTrackAdd(sequence: event.sequence, currentTime: event.current_time, duration: event.duration)
        case LUX_EVENT_AUDIOTRACKREMOVE: .audioTrackRemove(sequence: event.sequence, currentTime: event.current_time, duration: event.duration)
        case LUX_EVENT_AUDIOTRACKSCHANGE: .audioTracksChange(sequence: event.sequence, currentTime: event.current_time, duration: event.duration)
        case LUX_EVENT_VIDEOTRACKADD: .videoTrackAdd(sequence: event.sequence, currentTime: event.current_time, duration: event.duration)
        case LUX_EVENT_VIDEOTRACKREMOVE: .videoTrackRemove(sequence: event.sequence, currentTime: event.current_time, duration: event.duration)
        case LUX_EVENT_VIDEOTRACKSCHANGE: .videoTracksChange(sequence: event.sequence, currentTime: event.current_time, duration: event.duration)
        case LUX_EVENT_TEXTTRACKADD: .textTrackAdd(sequence: event.sequence, currentTime: event.current_time, duration: event.duration)
        case LUX_EVENT_TEXTTRACKREMOVE: .textTrackRemove(sequence: event.sequence, currentTime: event.current_time, duration: event.duration)
        case LUX_EVENT_TEXTTRACKSCHANGE: .textTracksChange(sequence: event.sequence, currentTime: event.current_time, duration: event.duration)
        case LUX_EVENT_KEYSTATUSCHANGE: .keyStatusChange(sequence: event.sequence, currentTime: event.current_time, duration: event.duration)
        case LUX_EVENT_DRMSESSIONUPDATE: .drmSessionUpdate(sequence: event.sequence, currentTime: event.current_time, duration: event.duration)
        default: nil
        }
    }
}

private func luxNotify(_ userData: UnsafeMutableRawPointer?) {
    NotificationRegistry.shared.scheduleDrain(userData)
}
