import SwiftUI
import UIKit

@MainActor
protocol LuxPlayerStageTearDown: AnyObject {
    func tearDown()
}

@MainActor
final class LuxPlayerStageController<Content: View>: UIViewController, LuxPresentationHost, LuxPlayerStageTearDown {
    let stage: UIHostingController<Content>
    private weak var model: LuxUIModel?
    private var orientation = LuxFullscreenOrientation.landscape
    private var wantsFullscreen = false
    private var transitioning = false
    var presentFullscreen: (UIViewController, UIViewController, @escaping () -> Void) -> Bool = {
        presenter, controller, completion in
        presenter.present(controller, animated: true, completion: completion)
        return controller.presentingViewController != nil
    }
    private(set) var fullscreen: LuxFullscreenController?

    var isFullscreen: Bool { wantsFullscreen || fullscreen != nil }

    init(rootView: Content) {
        stage = UIHostingController(rootView: rootView)
        super.init(nibName: nil, bundle: nil)
    }

    @available(*, unavailable)
    required init?(coder: NSCoder) {
        return nil
    }

    override func viewDidLoad() {
        super.viewDidLoad()
        view.backgroundColor = .black
        stage.view.backgroundColor = .black
        adoptStage(into: self)
    }

    func configure(model: LuxUIModel, orientation: LuxFullscreenOrientation) {
        self.orientation = orientation
        guard model !== self.model || model.presentationHost !== self else { return }
        let previous = self.model
        if let previous, previous !== model, previous.presentationHost === self {
            previous.presentationHost = nil
        }
        self.model = model
        model.presentationHost = self
        if fullscreen != nil, previous !== model {
            handOverFullscreen(from: previous, to: model)
        }
    }

    private func handOverFullscreen(from previous: LuxUIModel?, to model: LuxUIModel) {
        Task { @MainActor [weak self, weak previous] in
            if let previous, previous.presentationHost == nil {
                previous.notifyPresentation(.inline)
            }
            guard let self, self.model === model else { return }
            self.reconcile()
        }
    }

    func present(_ presentation: LuxUIPresentation) {
        wantsFullscreen = presentation == .fullscreen
        reconcile()
    }

    func tearDown() {
        wantsFullscreen = false
        if let fullscreen {
            self.fullscreen = nil
            fullscreen.onDismissed = nil
            fullscreen.restoreOrientation()
            fullscreen.presentingViewController?.dismiss(animated: false)
            adoptStage(into: self)
            model?.notifyPresentation(.inline)
        }
        if model?.presentationHost === self {
            model?.presentationHost = nil
        }
        model = nil
    }

    private func reconcile() {
        guard !transitioning else { return }
        if wantsFullscreen == (fullscreen != nil) {
            model?.notifyPresentation(wantsFullscreen ? .fullscreen : .inline)
        } else if wantsFullscreen {
            enterFullscreen()
        } else {
            exitFullscreen()
        }
    }

    private func enterFullscreen() {
        guard let window = viewIfLoaded?.window, presentedViewController == nil else {
            wantsFullscreen = false
            model?.notifyPresentation(.inline)
            return
        }
        let controller = LuxFullscreenController()
        controller.prepare(for: orientation, in: window)
        controller.onEscape = { [weak self] in
            self?.model?.send(.toggleFullscreen)
        }
        controller.onDismissed = { [weak self] in
            self?.fullscreenWasDismissed()
        }
        fullscreen = controller
        transitioning = true
        controller.loadViewIfNeeded()
        adoptStage(into: controller)
        let presented = presentFullscreen(self, controller) {
            self.transitioning = false
            guard self.fullscreen === controller else {
                controller.presentingViewController?.dismiss(animated: false)
                return
            }
            controller.rotate()
            self.reconcile()
        }
        if !presented {
            fullscreenWasDismissed()
        }
    }

    private func exitFullscreen() {
        guard let controller = fullscreen else { return }
        transitioning = true
        controller.onDismissed = nil
        controller.restoreOrientation()
        let finish = {
            self.transitioning = false
            self.fullscreen = nil
            self.adoptStage(into: self)
            self.reconcile()
        }
        guard let presenter = controller.presentingViewController else {
            finish()
            return
        }
        presenter.dismiss(animated: true, completion: finish)
    }

    private func fullscreenWasDismissed() {
        fullscreen?.restoreOrientation()
        fullscreen = nil
        transitioning = false
        wantsFullscreen = false
        adoptStage(into: self)
        reconcile()
    }

    func adoptStage(into parent: UIViewController) {
        if stage.parent !== nil {
            stage.willMove(toParent: nil)
            stage.view.removeFromSuperview()
            stage.removeFromParent()
        }
        parent.addChild(stage)
        stage.view.frame = parent.view.bounds
        stage.view.autoresizingMask = [.flexibleWidth, .flexibleHeight]
        parent.view.addSubview(stage.view)
        stage.didMove(toParent: parent)
    }
}

final class LuxFullscreenController: UIViewController {
    var onEscape: (() -> Void)?
    var onDismissed: (() -> Void)?

    #if os(iOS)
    private var mask: UIInterfaceOrientationMask = .all
    private var appMask: UIInterfaceOrientationMask = .all
    private var previousMask: UIInterfaceOrientationMask?
    private weak var scene: UIWindowScene?
    #endif

    init() {
        super.init(nibName: nil, bundle: nil)
        modalPresentationStyle = .overFullScreen
        modalTransitionStyle = .crossDissolve
        #if os(iOS)
        modalPresentationCapturesStatusBarAppearance = true
        #endif
    }

    @available(*, unavailable)
    required init?(coder: NSCoder) {
        return nil
    }

    override func viewDidLoad() {
        super.viewDidLoad()
        view.backgroundColor = .black
        view.accessibilityIdentifier = "lux.fullscreen"
        view.accessibilityViewIsModal = true
    }

    override func viewDidDisappear(_ animated: Bool) {
        super.viewDidDisappear(animated)
        if isBeingDismissed || presentingViewController == nil {
            onDismissed?()
        }
    }

    override func accessibilityPerformEscape() -> Bool {
        guard let onEscape else { return false }
        onEscape()
        return true
    }

    #if os(iOS)
    override var supportedInterfaceOrientations: UIInterfaceOrientationMask { mask }

    override var prefersStatusBarHidden: Bool { true }

    override var prefersHomeIndicatorAutoHidden: Bool { true }

    static func orientationMask(
        for orientation: LuxFullscreenOrientation, idiom: UIUserInterfaceIdiom, appMask: UIInterfaceOrientationMask
    ) -> UIInterfaceOrientationMask {
        let wanted: UIInterfaceOrientationMask
        switch orientation {
        case .landscape: wanted = .landscape
        case .portrait: wanted = .portrait
        case .unchanged: return appMask
        }
        let allowed = wanted.intersection(appMask)
        return idiom == .phone && !allowed.isEmpty ? allowed : appMask
    }

    func prepare(for orientation: LuxFullscreenOrientation, in window: UIWindow) {
        guard let scene = window.windowScene else { return }
        self.scene = scene
        appMask = UIApplication.shared.supportedInterfaceOrientations(for: window)
        mask = Self.orientationMask(
            for: orientation, idiom: window.traitCollection.userInterfaceIdiom, appMask: appMask)
        if mask != appMask {
            previousMask = UIInterfaceOrientationMask(rawValue: 1 << scene.interfaceOrientation.rawValue)
        }
    }

    func rotate() {
        guard previousMask != nil else { return }
        request(mask)
    }

    func restoreOrientation() {
        guard let previousMask else { return }
        self.previousMask = nil
        mask = previousMask
        request(previousMask)
        mask = appMask
    }

    private func request(_ orientations: UIInterfaceOrientationMask) {
        setNeedsUpdateOfSupportedInterfaceOrientations()
        scene?.requestGeometryUpdate(.iOS(interfaceOrientations: orientations)) { _ in }
    }
    #else
    func prepare(for orientation: LuxFullscreenOrientation, in window: UIWindow) {}

    func rotate() {}

    func restoreOrientation() {}
    #endif
}
