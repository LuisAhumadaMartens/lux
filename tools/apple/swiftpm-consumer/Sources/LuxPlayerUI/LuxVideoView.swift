import LuxConsumer
import SwiftUI
import UIKit

public struct LuxVideoView: UIViewRepresentable {
    private let player: LuxPlayer
    private let captionBottomInset: CGFloat
    private let captionOverrides: DesignTokens.Overrides
    private var occupied: [CGRect] = []
    private var allowsPictureInPicture = false
    private var captionsSuspended = false
    private var presentationModel: LuxUIModel?

    public init(
        player: LuxPlayer,
        captionBottomInset: CGFloat = 0,
        captionOverrides: DesignTokens.Overrides = DesignTokens.Overrides()
    ) {
        self.player = player
        self.captionBottomInset = captionBottomInset
        self.captionOverrides = captionOverrides
    }

    public func avoidingCaptionObstacles(_ occupied: [CGRect]) -> LuxVideoView {
        var view = self
        view.occupied = occupied
        return view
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
        view.captionObstacles = occupied
        view.captionBottomInset = captionBottomInset
        view.captionOverrides = captionOverrides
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

    public var captionObstacles: [CGRect] = [] {
        didSet { captions?.occupied = captionObstacles }
    }

    public var captionBottomInset: CGFloat = 0 {
        didSet { captions?.bottomInset = captionBottomInset }
    }

    public var captionOverrides = DesignTokens.Overrides() {
        didSet { captions?.overrides = captionOverrides }
    }

    private(set) var captions: LuxCaptionDriver?

    public private(set) var failure: LuxError?

    public init(player: LuxPlayer? = nil) {
        super.init(frame: .zero)
        backgroundColor = .black
        isUserInteractionEnabled = false
        self.player = player
        attach()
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
            driver.occupied = captionObstacles
            driver.bottomInset = captionBottomInset
            driver.overrides = captionOverrides
            driver.suspended = captionsSuspended
            captions = driver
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
