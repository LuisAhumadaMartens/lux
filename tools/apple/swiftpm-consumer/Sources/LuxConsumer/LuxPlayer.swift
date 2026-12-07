import Lux
import Foundation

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
}

@MainActor
public final class LuxPlayer {
    private var handle: lux_handle = 0
    private let notification = NotificationReference()
    private var notificationID: UInt?
    private var eventContinuations: [UUID: AsyncStream<LuxEvent>.Continuation] = [:]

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

    public init() throws {
        var config = lux_player_config()
        config.struct_size = UInt32(MemoryLayout<lux_player_config>.size)
        config.notify = luxNotify
        let registration = NotificationRegistry.shared.register(notification)
        notificationID = registration.id
        config.user_data = registration.userData
        do {
            try Self.check(lux_player_create(&config, &handle))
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
        try Self.check(lux_player_destroy(handle))
        handle = 0
        if let notificationID {
            NotificationRegistry.shared.remove(notificationID)
            self.notificationID = nil
        }
        for continuation in eventContinuations.values {
            continuation.finish()
        }
        eventContinuations.removeAll()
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
        let bytes = Array(source.utf8)
        try bytes.withUnsafeBufferPointer { buffer in
            try Self.check(lux_player_set_source(handle, buffer.baseAddress, buffer.count))
        }
    }

    public func load() throws {
        try Self.check(lux_player_load(handle))
    }

    public func play() throws {
        try Self.check(lux_player_play(handle))
    }

    public func pause() throws {
        try Self.check(lux_player_pause(handle))
    }

    public func fastSeek(to value: Double) throws {
        try Self.check(lux_player_fast_seek(handle, value))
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
        var event = lux_event()
        event.struct_size = UInt32(MemoryLayout<lux_event>.size)
        while true {
            var available: UInt8 = 0
            guard lux_player_poll_event(handle, &event, &available) == LUX_STATUS_OK,
                  available != 0 else {
                return
            }
            if let mapped = Self.map(event) {
                for continuation in eventContinuations.values {
                    continuation.yield(mapped)
                }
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

    private static func check(_ status: lux_status) throws {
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
        default: nil
        }
    }
}

private func luxNotify(_ userData: UnsafeMutableRawPointer?) {
    NotificationRegistry.shared.scheduleDrain(userData)
}
