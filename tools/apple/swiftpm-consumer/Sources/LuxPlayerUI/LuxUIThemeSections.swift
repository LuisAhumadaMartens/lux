import Foundation
import SwiftUI

public struct LuxUIThemeColor: Sendable, Equatable, Decodable {
    public let space: String
    public let red: Double
    public let green: Double
    public let blue: Double
    public let alpha: Double

    public init(space: String, red: Double, green: Double, blue: Double, alpha: Double = 1) {
        self.space = space
        self.red = red
        self.green = green
        self.blue = blue
        self.alpha = alpha
    }

    public var cgColor: CGColor {
        let name: CFString =
            switch space {
            case "display-p3": CGColorSpace.displayP3
            case "rec2020": CGColorSpace.itur_2020
            default: CGColorSpace.sRGB
            }
        let components = [CGFloat(red), CGFloat(green), CGFloat(blue), CGFloat(alpha)]
        if let colorSpace = CGColorSpace(name: name),
           let color = CGColor(colorSpace: colorSpace, components: components) {
            return color
        }
        return CGColor(srgbRed: components[0], green: components[1], blue: components[2], alpha: components[3])
    }

    public var color: Color { Color(cgColor: cgColor) }

    init?(hex: String) {
        guard hex.hasPrefix("#") else { return nil }
        let digits = hex.dropFirst()
        guard digits.count == 6 || digits.count == 8, let value = UInt64(digits, radix: 16) else { return nil }
        let rgba = digits.count == 6 ? value << 8 | 0xff : value
        self.init(
            space: "srgb",
            red: Double((rgba >> 24) & 0xff) / 255,
            green: Double((rgba >> 16) & 0xff) / 255,
            blue: Double((rgba >> 8) & 0xff) / 255,
            alpha: Double(rgba & 0xff) / 255)
    }
}

public enum LuxUIThemeValue: Sendable, Equatable {
    case color(LuxUIThemeColor)
    case number(Double)
    case families([String])
    case unsupported
}

public struct LuxUIThemeToken: Sendable, Equatable, Decodable {
    public let type: String
    public let value: LuxUIThemeValue

    private enum CodingKeys: String, CodingKey {
        case type, value
    }

    public init(from decoder: Decoder) throws {
        let container = try decoder.container(keyedBy: CodingKeys.self)
        type = try container.decode(String.self, forKey: .type)
        switch type {
        case "color":
            value = .color(try container.decode(LuxUIThemeColor.self, forKey: .value))
        case "dimension", "duration", "number", "fontWeight":
            value = .number(try container.decode(Double.self, forKey: .value))
        case "fontFamily":
            value = .families(try container.decode([String].self, forKey: .value))
        default:
            value = .unsupported
        }
    }
}

struct LuxUIThemeTokensSection: Decodable {
    let version: UInt64
    let tokens: [String: LuxUIThemeToken]
}

public struct LuxUIThemeNode: Sendable, Equatable, Decodable {
    public let element: String
    public let parent: Int?
    public let attributes: [String: String]
    public let commands: [LuxUIPathCommand]

    private enum CodingKeys: String, CodingKey {
        case element, parent, attributes, commands
    }

    public init(from decoder: Decoder) throws {
        let container = try decoder.container(keyedBy: CodingKeys.self)
        element = try container.decode(String.self, forKey: .element)
        parent = try container.decodeIfPresent(Int.self, forKey: .parent)
        attributes = try container.decodeIfPresent([String: String].self, forKey: .attributes) ?? [:]
        commands = try container.decodeIfPresent([LuxUIPathCommand].self, forKey: .commands) ?? []
    }
}

public enum LuxUIPathCommand: Sendable, Equatable, Decodable {
    case move(CGPoint)
    case line(CGPoint)
    case cubic(CGPoint, CGPoint, CGPoint)
    case close

    public init(from decoder: Decoder) throws {
        var container = try decoder.unkeyedContainer()
        let name = try container.decode(String.self)
        func point() throws -> CGPoint {
            let x = try container.decode(Double.self)
            let y = try container.decode(Double.self)
            return CGPoint(x: x, y: y)
        }
        switch name {
        case "M": self = .move(try point())
        case "L": self = .line(try point())
        case "C": self = .cubic(try point(), try point(), try point())
        case "Z": self = .close
        default:
            throw DecodingError.dataCorruptedError(in: container, debugDescription: "unknown path command \(name)")
        }
    }
}

public struct LuxUIThemeDrawing: Sendable, Equatable, Decodable {
    public let viewBox: CGRect
    public let nodes: [LuxUIThemeNode]

    private enum CodingKeys: String, CodingKey {
        case viewBox = "view_box"
        case nodes
    }

    public init(from decoder: Decoder) throws {
        let container = try decoder.container(keyedBy: CodingKeys.self)
        let box = try container.decode([Double].self, forKey: .viewBox)
        guard box.count == 4, box[2] > 0, box[3] > 0 else {
            throw DecodingError.dataCorruptedError(
                forKey: .viewBox, in: container, debugDescription: "a view box is four numbers with a positive size")
        }
        viewBox = CGRect(x: box[0], y: box[1], width: box[2], height: box[3])
        nodes = try container.decode([LuxUIThemeNode].self, forKey: .nodes)
    }
}

struct LuxUIThemeIconsSection: Decodable {
    let version: UInt64
    let icons: [String: LuxUIThemeDrawing]
    let decorations: [String: LuxUIThemeDrawing]
}

public struct LuxUIThemeSurface: Sendable, Equatable, Decodable {
    public let kind: String
    public let color: LuxUIThemeColor?
    public let tint: LuxUIThemeColor?
    public let fallback: LuxUIThemeColor?
    public let decoration: String?

    public var fill: LuxUIThemeColor? {
        switch kind {
        case "solid", "scrim": color
        case "glass": fallback
        default: nil
        }
    }
}

struct LuxUIThemeSurfacesSection: Decodable {
    let version: UInt64
    let surfaces: [String: LuxUIThemeSurface]
}

public struct LuxUIResolvedTheme: Sendable, Equatable {
    public internal(set) var tokens: [String: LuxUIThemeToken] = [:]
    public internal(set) var icons: [String: LuxUIThemeDrawing] = [:]
    public internal(set) var decorations: [String: LuxUIThemeDrawing] = [:]
    public internal(set) var surfaces: [String: LuxUIThemeSurface] = [:]

    public init() {}

    public func color(_ id: ThemeTokenId) -> LuxUIThemeColor? {
        guard case .color(let color) = tokens[id.rawValue]?.value else { return nil }
        return color
    }

    public func number(_ id: ThemeTokenId) -> Double? {
        guard case .number(let number) = tokens[id.rawValue]?.value else { return nil }
        return number
    }

    public func families(_ id: ThemeTokenId) -> [String]? {
        guard case .families(let families) = tokens[id.rawValue]?.value else { return nil }
        return families
    }
}

public struct LuxUILayoutItem: Sendable, Equatable, Decodable {
    public let item: String
    public let grow: Bool
    public let slot: String?
    public let controls: [String]

    private enum CodingKeys: String, CodingKey {
        case item, grow, slot, controls
    }

    init(item: String, grow: Bool, slot: String? = nil, controls: [String] = []) {
        self.item = item
        self.grow = grow
        self.slot = slot
        self.controls = controls
    }

    public init(from decoder: Decoder) throws {
        let container = try decoder.container(keyedBy: CodingKeys.self)
        item = try container.decode(String.self, forKey: .item)
        grow = try container.decodeIfPresent(Bool.self, forKey: .grow) ?? false
        slot = try container.decodeIfPresent(String.self, forKey: .slot)
        controls = try container.decodeIfPresent([String].self, forKey: .controls) ?? []
    }
}

extension [LuxUILayoutItem] {
    var progressLines: [[LuxUILayoutItem]] {
        let progress = filter { $0.item == "progress" }
        guard !progress.isEmpty, progress.count < count else { return [self] }
        let others = map { $0.item == "progress" ? LuxUILayoutItem(item: "spacer", grow: true) : $0 }
        return [progress, others]
    }
}

public struct LuxUILayoutRegion: Sendable, Equatable, Decodable {
    public let region: String
    public let surface: String?
    public let rows: [[LuxUILayoutItem]]
}

public struct LuxUIThemeLayout: Sendable, Equatable, Decodable {
    public let version: UInt64
    public let active: Bool
    public let name: String
    public let regions: [LuxUILayoutRegion]
    public let adBand: [String]

    public static let empty = LuxUIThemeLayout(version: 0, active: false, name: "", regions: [], adBand: [])

    public init(version: UInt64, active: Bool, name: String, regions: [LuxUILayoutRegion], adBand: [String]) {
        self.version = version
        self.active = active
        self.name = name
        self.regions = regions
        self.adBand = adBand
    }

    private enum CodingKeys: String, CodingKey {
        case version, active, name, regions
        case adBand = "ad_band"
    }

    public func region(_ name: String) -> LuxUILayoutRegion? {
        regions.first { $0.region == name && !$0.rows.isEmpty }
    }

    public func contains(item: String) -> Bool {
        regions.contains { region in region.rows.contains { row in row.contains { $0.item == item } } }
    }

    var combinesTime: Bool {
        !(contains(item: "time_primary") && contains(item: "time_secondary"))
    }

    func timeSide(for item: String) -> LuxUITimeSide {
        combinesTime || item == "time_primary" ? .primary : .secondary
    }
}

public struct LuxUIProgress: Sendable, Equatable, Decodable {
    public let version: UInt64
    public let visible: Bool
    public let timeMode: String
    public let timeToggle: Bool

    public static let empty = LuxUIProgress(version: 0, visible: true, timeMode: "elapsed_total", timeToggle: false)

    public init(version: UInt64, visible: Bool, timeMode: String, timeToggle: Bool) {
        self.version = version
        self.visible = visible
        self.timeMode = timeMode
        self.timeToggle = timeToggle
    }

    private enum CodingKeys: String, CodingKey {
        case version, visible
        case timeMode = "time_mode"
        case timeToggle = "time_toggle"
    }
}

public struct LuxUIAspectRatio: Sendable, Equatable, Decodable {
    public let width: Int
    public let height: Int
}

public struct LuxUISize: Sendable, Equatable, Decodable {
    public let version: UInt64
    public let active: Bool
    public let mode: String
    public let latched: Bool
    public let aspectRatio: LuxUIAspectRatio

    public static let empty = LuxUISize(
        version: 0, active: false, mode: "fixed", latched: false,
        aspectRatio: LuxUIAspectRatio(width: 16, height: 9))

    public init(version: UInt64, active: Bool, mode: String, latched: Bool, aspectRatio: LuxUIAspectRatio) {
        self.version = version
        self.active = active
        self.mode = mode
        self.latched = latched
        self.aspectRatio = aspectRatio
    }

    private enum CodingKeys: String, CodingKey {
        case version, active, mode, latched
        case aspectRatio = "aspect_ratio"
    }

    public var ratio: CGFloat? {
        guard active, aspectRatio.width > 0, aspectRatio.height > 0 else { return nil }
        return CGFloat(aspectRatio.width) / CGFloat(aspectRatio.height)
    }
}
