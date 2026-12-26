import AVFoundation
import SwiftUI
import UIKit

public struct LuxVideoPresentation: Sendable, Equatable {
    public enum Fit: Sendable, Equatable {
        case contain
        case cover
        case stretch
    }

    public var fit: Fit
    public var fill: LuxUIThemeColor

    public init(
        fit: Fit = .contain, fill: LuxUIThemeColor = LuxUIThemeColor(space: "srgb", red: 0, green: 0, blue: 0)
    ) {
        self.fit = fit
        self.fill = fill
    }
}

extension LuxVideoPresentation.Fit {
    var videoGravity: AVLayerVideoGravity {
        switch self {
        case .contain: .resizeAspect
        case .cover: .resizeAspectFill
        case .stretch: .resize
        }
    }
}

extension LuxUIModel {
    public var videoPresentation: LuxVideoPresentation {
        let modes = viewModel.modes
        let fit: LuxVideoPresentation.Fit =
            switch modes.videoFit {
            case "cover": .cover
            case "stretch": .stretch
            default: .contain
            }
        var presentation = LuxVideoPresentation(fit: fit)
        if let fill = fillColor(modes.videoFillColor) {
            presentation.fill = fill
        }
        return presentation
    }

    private func fillColor(_ text: String?) -> LuxUIThemeColor? {
        guard let text else { return nil }
        if text.hasPrefix("{"), text.hasSuffix("}") {
            guard let token = viewModel.theme.tokens[String(text.dropFirst().dropLast())],
                  case .color(let color) = token.value else { return nil }
            return color
        }
        return LuxUIThemeColor(hex: text)
    }
}

struct LuxUIAspectLayout: Layout {
    let ratio: CGFloat?

    func sizeThatFits(proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) -> CGSize {
        guard let ratio else {
            return subviews.first?.sizeThatFits(proposal) ?? proposal.replacingUnspecifiedDimensions()
        }
        let width = proposal.width ?? proposal.height.map { $0 * ratio } ?? 320
        let height = proposal.height ?? width / ratio
        if width.isFinite, width <= height * ratio {
            return CGSize(width: width, height: width / ratio)
        }
        return CGSize(width: height * ratio, height: height)
    }

    func placeSubviews(in bounds: CGRect, proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) {
        for subview in subviews {
            subview.place(
                at: CGPoint(x: bounds.midX, y: bounds.midY), anchor: .center,
                proposal: ProposedViewSize(bounds.size))
        }
    }
}

struct LuxUIAspectRatioModifier: ViewModifier {
    let model: LuxUIModel

    func body(content: Content) -> some View {
        LuxUIAspectLayout(ratio: model.viewModel.size.ratio) {
            content
        }
    }
}

extension View {
    public func luxPlayerAspectRatio(_ model: LuxUIModel) -> some View {
        modifier(LuxUIAspectRatioModifier(model: model))
    }
}

struct LuxUIDisplayGamutKey: UITraitBridgedEnvironmentKey {
    static let defaultValue = UIDisplayGamut.unspecified

    static func read(from traitCollection: UITraitCollection) -> UIDisplayGamut {
        traitCollection.displayGamut
    }

    static func write(to mutableTraits: inout UIMutableTraits, value: UIDisplayGamut) {
        mutableTraits.displayGamut = value
    }
}

extension EnvironmentValues {
    var luxDisplayGamut: UIDisplayGamut {
        get { self[LuxUIDisplayGamutKey.self] }
        set { self[LuxUIDisplayGamutKey.self] = newValue }
    }
}
