import AVFoundation
import LuxConsumer
import SwiftUI
import UIKit

public struct LuxVideoView: UIViewRepresentable {
    private let player: LuxPlayer
    private let captionBottomInset: CGFloat
    private let captionOverrides: DesignTokens.Overrides
    private let presentation: LuxVideoPresentation
    private var allowsPictureInPicture = false
    private var captionsSuspended = false
    private var presentationModel: LuxUIModel?

    public init(
        player: LuxPlayer,
        captionBottomInset: CGFloat = 0,
        captionOverrides: DesignTokens.Overrides = DesignTokens.Overrides(),
        presentation: LuxVideoPresentation = LuxVideoPresentation()
    ) {
        self.presentation = presentation
        self.player = player
        self.captionBottomInset = captionBottomInset
        self.captionOverrides = captionOverrides
    }

    func presented(by model: LuxUIModel, allowsPictureInPicture: Bool, inPictureInPicture: Bool) -> LuxVideoView {
        var view = self
        view.presentationModel = model
        view.allowsPictureInPicture = allowsPictureInPicture
        view.captionsSuspended = inPictureInPicture
        return view
    }

    public func makeUIView(context: Context) -> LuxVideoUIView {
        let view = LuxVideoUIView(player: player)
        update(view)
        return view
    }

    public func updateUIView(_ view: LuxVideoUIView, context: Context) {
        view.player = player
        update(view)
    }

    private func update(_ view: LuxVideoUIView) {
        view.captionBottomInset = captionBottomInset
        view.captionOverrides = captionOverrides
        view.presentation = presentation
        view.presentationModel = presentationModel
        view.allowsPictureInPicture = allowsPictureInPicture
        view.captionsSuspended = captionsSuspended
    }

    public static func dismantleUIView(_ view: LuxVideoUIView, coordinator: ()) {
        view.player = nil
    }
}

public final class LuxVideoUIView: UIView {
    public var player: LuxPlayer? {
        didSet {
            guard player !== oldValue else { return }
            if let observer {
                oldValue?.removeDrainObserver(observer)
                self.observer = nil
            }
            discardPictureInPicture()
            oldValue?.detachVideoOutput(layer)
            captions?.invalidate()
            captions = nil
            attach()
            preparePictureInPicture()
        }
    }

    var captionsSuspended = false {
        didSet { captions?.suspended = captionsSuspended }
    }

    var allowsPictureInPicture = false {
        didSet {
            guard allowsPictureInPicture != oldValue else { return }
            if allowsPictureInPicture {
                preparePictureInPicture()
            } else {
                discardPictureInPicture()
            }
        }
    }

    weak var presentationModel: LuxUIModel? {
        didSet {
            guard presentationModel !== oldValue, let pictureInPicture else { return }
            oldValue?.detach(pictureInPicture)
            presentationModel?.attach(pictureInPicture)
        }
    }

    private(set) var pictureInPicture: LuxPictureInPicture?

    public var captionBottomInset: CGFloat = 0 {
        didSet { captions?.bottomInset = captionBottomInset }
    }

    public var captionOverrides = DesignTokens.Overrides() {
        didSet { captions?.overrides = captionOverrides }
    }

    public var presentation = LuxVideoPresentation() {
        didSet {
            guard presentation != oldValue else { return }
            applyPresentation()
        }
    }

    private(set) var captions: LuxCaptionDriver?
    private var observer: UUID?

    public private(set) var failure: LuxError?

    public init(player: LuxPlayer? = nil) {
        super.init(frame: .zero)
        backgroundColor = .black
        clipsToBounds = true
        isUserInteractionEnabled = false
        self.player = player
        attach()
    }

    isolated deinit {
        if let observer {
            player?.removeDrainObserver(observer)
        }
    }

    public override func layoutSubviews() {
        super.layoutSubviews()
        applyVideoGravity()
    }

    private func applyPresentation() {
        backgroundColor = UIColor(cgColor: presentation.fill.cgColor)
        applyVideoGravity()
    }

    private func applyVideoGravity() {
        let gravity = presentation.fit.videoGravity
        for sublayer in layer.sublayers ?? [] {
            if let display = sublayer as? AVSampleBufferDisplayLayer, display.videoGravity != gravity {
                display.videoGravity = gravity
            } else if let playerLayer = sublayer as? AVPlayerLayer, playerLayer.videoGravity != gravity {
                playerLayer.videoGravity = gravity
            }
        }
    }

    @available(*, unavailable)
    public required init?(coder: NSCoder) {
        return nil
    }

    public override func didMoveToWindow() {
        super.didMoveToWindow()
        if window != nil {
            attach()
        }
        captions?.windowChanged()
    }

    private func preparePictureInPicture() {
        guard allowsPictureInPicture, pictureInPicture == nil, let player else { return }
        let adapter = LuxPictureInPicture(player: player, layer: layer)
        pictureInPicture = adapter
        presentationModel?.attach(adapter)
    }

    private func discardPictureInPicture() {
        guard let adapter = pictureInPicture else { return }
        pictureInPicture = nil
        presentationModel?.detach(adapter)
        adapter.invalidate()
    }

    private func attach() {
        guard let player else {
            failure = nil
            return
        }
        if captions == nil {
            let driver = LuxCaptionDriver(player: player, host: self)
            driver.bottomInset = captionBottomInset
            driver.overrides = captionOverrides
            driver.suspended = captionsSuspended
            captions = driver
        }
        if observer == nil {
            observer = player.addDrainObserver { [weak self] in
                self?.applyVideoGravity()
            }
        }
        do {
            try player.setVideoOutput(layer)
            failure = nil
        } catch let error as LuxError {
            failure = error
        } catch {
            failure = .unknown(-1)
        }
    }
}
