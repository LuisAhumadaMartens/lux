import AVKit
import LuxConsumer
import SwiftUI
import UIKit

extension LuxUIModel {
    public func connect(_ pictureInPicture: LuxPictureInPicture) {
        bindPictureInPicture(pictureInPicture)
        reportPresentationAvailable(.pictureInPicture, pictureInPicture.isAvailable)
    }

    func bindPictureInPicture(_ pictureInPicture: LuxPictureInPicture) {
        pictureInPicture.availabilityDidChange = { [weak self] available in
            self?.reportPresentationAvailable(.pictureInPicture, available)
        }
        pictureInPicture.activeDidChange = { [weak self] active in
            guard let self else { return }
            if active {
                notifyPresentation(.pictureInPicture)
            } else if viewModel.modes.presentation == LuxUIModel.pictureInPicturePresentation {
                notifyPresentation(.inline)
            }
        }
    }

    @discardableResult
    public func perform(_ effect: LuxUIEffect, with pictureInPicture: LuxPictureInPicture) -> Bool {
        guard case .requestPresentation(let presentation) = effect else { return false }
        if presentation == .pictureInPicture {
            pictureInPicture.start()
            return true
        }
        guard pictureInPicture.isActive else { return false }
        pictureInPicture.stop()
        return presentation == .inline
    }

    static let pictureInPicturePresentation = "picture_in_picture"
}

public struct LuxRoutePickerView: UIViewRepresentable {
    private let prioritizesVideoDevices: Bool

    public init(prioritizesVideoDevices: Bool = true) {
        self.prioritizesVideoDevices = prioritizesVideoDevices
    }

    public func makeUIView(context: Context) -> AVRoutePickerView {
        let view = AVRoutePickerView()
        view.prioritizesVideoDevices = prioritizesVideoDevices
        return view
    }

    public func updateUIView(_ view: AVRoutePickerView, context: Context) {
        view.prioritizesVideoDevices = prioritizesVideoDevices
    }
}
