import LuxConsumer
import SwiftUI
import UIKit

public enum LuxFullscreenOrientation: Sendable, Equatable {
    case landscape
    case portrait
    case unchanged
}

public struct LuxPlayerView<AdLayer: View>: UIViewControllerRepresentable {
    private let player: LuxPlayer
    private let model: LuxUIModel
    private let icons: LuxUIIcons?
    private let density: DesignTokens.Density
    private let overrides: DesignTokens.Overrides
    private let remote: LuxRemoteController?
    private let fullscreenOrientation: LuxFullscreenOrientation
    private let allowsPictureInPicture: Bool
    private let adLayer: AdLayer

    public init(
        player: LuxPlayer,
        model: LuxUIModel,
        icons: LuxUIIcons? = nil,
        density: DesignTokens.Density = .phone,
        overrides: DesignTokens.Overrides = DesignTokens.Overrides(),
        remote: LuxRemoteController? = nil,
        fullscreenOrientation: LuxFullscreenOrientation = .landscape,
        allowsPictureInPicture: Bool = false,
        @ViewBuilder adLayer: () -> AdLayer
    ) {
        self.player = player
        self.model = model
        self.icons = icons
        self.density = density
        self.overrides = overrides
        self.remote = remote
        self.fullscreenOrientation = fullscreenOrientation
        self.allowsPictureInPicture = allowsPictureInPicture
        self.adLayer = adLayer()
    }

    public func makeUIViewController(context: Context) -> UIViewController {
        let controller = LuxPlayerStageController(rootView: stage)
        controller.configure(model: model, orientation: fullscreenOrientation)
        return controller
    }

    public func updateUIViewController(_ controller: UIViewController, context: Context) {
        guard let controller = controller as? LuxPlayerStageController<LuxPlayerStage<AdLayer>> else { return }
        controller.stage.rootView = stage
        controller.configure(model: model, orientation: fullscreenOrientation)
    }

    public static func dismantleUIViewController(_ controller: UIViewController, coordinator: ()) {
        (controller as? any LuxPlayerStageTearDown)?.tearDown()
    }

    private var stage: LuxPlayerStage<AdLayer> {
        LuxPlayerStage(
            player: player, model: model, icons: icons, density: density, overrides: overrides, remote: remote,
            allowsPictureInPicture: allowsPictureInPicture, adLayer: adLayer)
    }
}

extension LuxPlayerView where AdLayer == EmptyView {
    public init(
        player: LuxPlayer,
        model: LuxUIModel,
        icons: LuxUIIcons? = nil,
        density: DesignTokens.Density = .phone,
        overrides: DesignTokens.Overrides = DesignTokens.Overrides(),
        remote: LuxRemoteController? = nil,
        fullscreenOrientation: LuxFullscreenOrientation = .landscape,
        allowsPictureInPicture: Bool = false
    ) {
        self.init(
            player: player, model: model, icons: icons, density: density, overrides: overrides, remote: remote,
            fullscreenOrientation: fullscreenOrientation, allowsPictureInPicture: allowsPictureInPicture
        ) {
            EmptyView()
        }
    }
}

private struct LuxCaptionObstacles: PreferenceKey {
    static let defaultValue: [CGRect] = []

    static func reduce(value: inout [CGRect], nextValue: () -> [CGRect]) {
        value += nextValue()
    }
}

extension View {
    public func luxCaptionObstacle() -> some View {
        background {
            GeometryReader { proxy in
                Color.clear.preference(key: LuxCaptionObstacles.self, value: [proxy.frame(in: .global)])
            }
        }
    }
}

struct LuxPlayerStage<AdLayer: View>: View {
    let player: LuxPlayer
    let model: LuxUIModel
    let icons: LuxUIIcons?
    let density: DesignTokens.Density
    let overrides: DesignTokens.Overrides
    let remote: LuxRemoteController?
    var allowsPictureInPicture = false
    let adLayer: AdLayer

    @State private var videoBounds = CGRect.zero
    @State private var occupied: [CGRect] = []

    var body: some View {
        ZStack {
            Color.black.ignoresSafeArea()
            LuxVideoView(
                player: player,
                captionOverrides: overrides
            )
            .avoidingCaptionObstacles(occupied.map { $0.offsetBy(dx: -videoBounds.minX, dy: -videoBounds.minY) })
            .presented(
                by: model, allowsPictureInPicture: allowsPictureInPicture,
                inPictureInPicture: model.viewModel.modes.pip.suspended)
            .onGeometryChange(for: CGRect.self) { $0.frame(in: .global) } action: { videoBounds = $0 }
            .ignoresSafeArea()
            adLayer
                .allowsHitTesting(model.viewModel.modes.ad.active)
            LuxPlayerControls(model: model, icons: icons, density: density, overrides: overrides, remote: remote)
                .id(ObjectIdentifier(model))
        }
        .onPreferenceChange(LuxCaptionObstacles.self) { occupied = $0 }
    }
}
