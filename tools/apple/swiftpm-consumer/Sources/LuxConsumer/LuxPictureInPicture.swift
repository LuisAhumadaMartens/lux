import AVFoundation
import AVKit
import CoreMedia
import QuartzCore

package struct LuxPictureInPictureOptions: Equatable, Sendable {
    package var enabled: Bool
    package var automatic: Bool

    package init(enabled: Bool = true, automatic: Bool = false) {
        self.enabled = enabled
        self.automatic = automatic
    }

    @MainActor
    static func read(from player: LuxPlayer) -> LuxPictureInPictureOptions {
        var options = LuxPictureInPictureOptions()
        if let enabled = try? player.setting(for: LuxSettings.uiPipEnabled) {
            options.enabled = enabled
        }
        if let automatic = try? player.setting(for: LuxSettings.uiPipAutoEnter) {
            options.automatic = automatic
        }
        return options
    }
}

package struct LuxPictureInPictureTimeRange: Equatable, Sendable {
    package var start: Double
    package var duration: Double

    package init(_ snapshot: LuxPlaybackSnapshot?) {
        start = 0
        duration = .infinity
        guard let snapshot else { return }
        if snapshot.isLive {
            if let window = snapshot.seekable {
                start = window.lowerBound
                duration = window.upperBound - window.lowerBound
            }
        } else if let known = snapshot.knownDuration {
            duration = known
        }
    }

    var coreMedia: CMTimeRange {
        CMTimeRange(
            start: CMTime(seconds: start, preferredTimescale: 1_000_000),
            duration: duration.isFinite
                ? CMTime(seconds: duration, preferredTimescale: 1_000_000)
                : .positiveInfinity
        )
    }
}

@MainActor
package protocol LuxPictureInPictureWindowOwner: AnyObject {
    var isPlaybackPaused: Bool { get }
    var timeRange: LuxPictureInPictureTimeRange { get }
    func setPlaying(_ playing: Bool)
    func skip(by seconds: Double)
    func windowDidChange(active: Bool)
    func windowPossibilityDidChange()
    func restoreInterface(_ completion: @escaping (Bool) -> Void)
}

@MainActor
package protocol LuxPictureInPictureWindow: AnyObject {
    var isPossible: Bool { get }
    var isActive: Bool { get }
    var startsAutomatically: Bool { get set }
    func start()
    func stop()
    func invalidatePlaybackState()
    func discard()
}

@MainActor
public final class LuxPictureInPicture {
    public static var isSupported: Bool { AVPictureInPictureController.isPictureInPictureSupported() }

    public private(set) var isActive = false
    public var activeDidChange: (@MainActor (Bool) -> Void)?
    public var restoreUserInterface: (@MainActor (@escaping (Bool) -> Void) -> Void)?
    package var availabilityDidChange: (@MainActor (Bool) -> Void)?
    package var isAvailable: Bool { isActive || window?.isPossible == true }

    public var isPossible: Bool {
        refresh()
        return mayStart && window?.isPossible == true
    }

    private let transport: any LuxSystemTransport
    private let layer: CALayer
    private let options: @MainActor () -> LuxPictureInPictureOptions
    private let makeWindow: @MainActor (CALayer, any LuxPictureInPictureWindowOwner) -> (any LuxPictureInPictureWindow)?
    private var window: (any LuxPictureInPictureWindow)?
    private var content: CALayer?
    private var owner: Owner?
    private var observation: Task<Void, Never>?
    private var invalidated = false
    private var reportedAvailable = false
    private var shown: (paused: Bool, range: LuxPictureInPictureTimeRange)?

    public convenience init(player: LuxPlayer, layer: CALayer) {
        self.init(
            transport: LuxPlayerTransport(player: player),
            layer: layer,
            options: { [weak player] in
                player.map { LuxPictureInPictureOptions.read(from: $0) }
                    ?? LuxPictureInPictureOptions(enabled: false)
            },
            makeWindow: { LuxSystemPictureInPictureWindow(content: $0, owner: $1) }
        )
        let events = player.events
        observation = Task { [weak self] in
            for await _ in events {
                guard let self else { return }
                self.refresh()
            }
            self?.invalidate()
        }
    }

    package init(
        transport: any LuxSystemTransport,
        layer: CALayer,
        options: @escaping @MainActor () -> LuxPictureInPictureOptions,
        makeWindow: @escaping @MainActor (CALayer, any LuxPictureInPictureWindowOwner) -> (any LuxPictureInPictureWindow)?
    ) {
        self.transport = transport
        self.layer = layer
        self.options = options
        self.makeWindow = makeWindow
        refresh()
    }

    isolated deinit {
        invalidate()
    }

    @discardableResult
    public func start() -> Bool {
        refresh()
        guard mayStart, let window, window.isPossible else { return false }
        window.start()
        return true
    }

    public func stop() {
        window?.stop()
    }

    public func invalidate() {
        guard !invalidated else { return }
        discardWindow()
        invalidated = true
        observation?.cancel()
        observation = nil
        publishAvailability()
    }

    private var mayStart: Bool {
        guard options().enabled, let snapshot = transport.snapshot() else { return false }
        return !snapshot.inAdBreak
    }

    package func refresh() {
        guard !invalidated else { return }
        defer { publishAvailability() }
        let current = options()
        let picture = current.enabled
            ? layer.sublayers?.first { $0 is AVSampleBufferDisplayLayer || $0 is AVPlayerLayer }
            : nil
        if window != nil && picture !== content {
            discardWindow()
        }
        if window == nil, let picture {
            let owner = Owner(self)
            if let made = makeWindow(picture, owner) {
                self.owner = owner
                window = made
                content = picture
            }
        }
        guard let window else { return }
        let snapshot = transport.snapshot()
        window.startsAutomatically =
            current.automatic && snapshot?.playing == true && snapshot?.inAdBreak == false
        let paused = snapshot?.playing != true
        let range = LuxPictureInPictureTimeRange(snapshot)
        if shown?.paused != paused || shown?.range != range {
            shown = (paused, range)
            window.invalidatePlaybackState()
        }
    }

    private func publishAvailability() {
        guard isAvailable != reportedAvailable else { return }
        reportedAvailable = isAvailable
        availabilityDidChange?(isAvailable)
    }

    private func discardWindow() {
        window?.discard()
        window = nil
        owner = nil
        content = nil
        shown = nil
        report(false)
    }

    private func report(_ active: Bool) {
        guard active != isActive else { return }
        isActive = active
        activeDidChange?(active)
        publishAvailability()
    }

    @MainActor
    private final class Owner: LuxPictureInPictureWindowOwner {
        private weak var model: LuxPictureInPicture?

        init(_ model: LuxPictureInPicture) {
            self.model = model
        }

        var isPlaybackPaused: Bool { model?.transport.snapshot()?.playing != true }

        var timeRange: LuxPictureInPictureTimeRange {
            LuxPictureInPictureTimeRange(model?.transport.snapshot())
        }

        func setPlaying(_ playing: Bool) {
            guard let model else { return }
            if playing {
                model.transport.play()
            } else {
                model.transport.pause()
            }
        }

        func skip(by seconds: Double) {
            guard let model, seconds.isFinite, let snapshot = model.transport.snapshot(),
                  snapshot.knownDuration != nil || snapshot.isLive,
                  let target = snapshot.seekTarget(snapshot.currentTime + seconds) else {
                return
            }
            model.transport.seek(to: target)
        }

        func windowDidChange(active: Bool) {
            model?.report(active)
        }

        func windowPossibilityDidChange() {
            model?.publishAvailability()
        }

        func restoreInterface(_ completion: @escaping (Bool) -> Void) {
            if let restore = model?.restoreUserInterface {
                restore(completion)
            } else {
                completion(true)
            }
        }
    }
}

@MainActor
package final class LuxSystemPictureInPictureWindow: NSObject, LuxPictureInPictureWindow {
    private weak var owner: (any LuxPictureInPictureWindowOwner)?
    private var controller: AVPictureInPictureController?
    private var possibilityObservation: NSKeyValueObservation?

    package init?(content: CALayer, owner: any LuxPictureInPictureWindowOwner) {
        guard AVPictureInPictureController.isPictureInPictureSupported() else { return nil }
        self.owner = owner
        super.init()
        if let samples = content as? AVSampleBufferDisplayLayer {
            controller = AVPictureInPictureController(
                contentSource: AVPictureInPictureController.ContentSource(
                    sampleBufferDisplayLayer: samples,
                    playbackDelegate: self))
        } else if let video = content as? AVPlayerLayer {
            controller = AVPictureInPictureController(playerLayer: video)
        }
        guard let controller else { return nil }
        controller.delegate = self
        possibilityObservation = controller.observe(\.isPictureInPicturePossible) { [weak self] _, _ in
            Task { @MainActor in
                self?.owner?.windowPossibilityDidChange()
            }
        }
    }

    package var isPossible: Bool { controller?.isPictureInPicturePossible == true }

    package var isActive: Bool { controller?.isPictureInPictureActive == true }

    package var startsAutomatically: Bool {
        get {
            #if os(iOS)
            controller?.canStartPictureInPictureAutomaticallyFromInline == true
            #else
            false
            #endif
        }
        set {
            #if os(iOS)
            controller?.canStartPictureInPictureAutomaticallyFromInline = newValue
            #endif
        }
    }

    package func start() {
        controller?.startPictureInPicture()
    }

    package func stop() {
        controller?.stopPictureInPicture()
    }

    package func invalidatePlaybackState() {
        controller?.invalidatePlaybackState()
    }

    package func discard() {
        possibilityObservation = nil
        controller?.delegate = nil
        controller?.stopPictureInPicture()
        controller = nil
        owner = nil
    }
}

extension LuxSystemPictureInPictureWindow: @preconcurrency AVPictureInPictureControllerDelegate {
    package func pictureInPictureControllerDidStartPictureInPicture(_ controller: AVPictureInPictureController) {
        owner?.windowDidChange(active: true)
    }

    package func pictureInPictureControllerDidStopPictureInPicture(_ controller: AVPictureInPictureController) {
        owner?.windowDidChange(active: false)
    }

    package func pictureInPictureController(
        _ controller: AVPictureInPictureController,
        failedToStartPictureInPictureWithError error: any Error
    ) {
        owner?.windowDidChange(active: false)
    }

    package func pictureInPictureController(
        _ controller: AVPictureInPictureController,
        restoreUserInterfaceForPictureInPictureStopWithCompletionHandler completionHandler: @escaping (Bool) -> Void
    ) {
        if let owner {
            owner.restoreInterface(completionHandler)
        } else {
            completionHandler(false)
        }
    }
}

extension LuxSystemPictureInPictureWindow: @preconcurrency AVPictureInPictureSampleBufferPlaybackDelegate {
    package func pictureInPictureController(_ controller: AVPictureInPictureController, setPlaying playing: Bool) {
        owner?.setPlaying(playing)
    }

    package func pictureInPictureControllerTimeRangeForPlayback(
        _ controller: AVPictureInPictureController
    ) -> CMTimeRange {
        (owner?.timeRange ?? LuxPictureInPictureTimeRange(nil)).coreMedia
    }

    package func pictureInPictureControllerIsPlaybackPaused(_ controller: AVPictureInPictureController) -> Bool {
        owner?.isPlaybackPaused ?? true
    }

    package func pictureInPictureController(
        _ controller: AVPictureInPictureController,
        didTransitionToRenderSize newRenderSize: CMVideoDimensions
    ) {}

    package func pictureInPictureController(
        _ controller: AVPictureInPictureController,
        skipByInterval skipInterval: CMTime,
        completion completionHandler: @escaping () -> Void
    ) {
        owner?.skip(by: skipInterval.seconds)
        completionHandler()
    }
}
