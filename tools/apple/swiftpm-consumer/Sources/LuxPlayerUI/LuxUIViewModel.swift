import Foundation

public enum LuxUITextArgument: Sendable, Equatable, Decodable {
    case integer(Int64)
    case number(Double)
    case string(String)

    public init(from decoder: Decoder) throws {
        let container = try decoder.singleValueContainer()
        if let value = try? container.decode(Int64.self) {
            self = .integer(value)
        } else if let value = try? container.decode(Double.self) {
            self = .number(value)
        } else {
            self = .string(try container.decode(String.self))
        }
    }

    var numeric: Double? {
        switch self {
        case .integer(let value): Double(value)
        case .number(let value): value
        case .string: nil
        }
    }

    var text: String {
        switch self {
        case .integer(let value): String(value)
        case .number(let value): String(value)
        case .string(let value): value
        }
    }
}

public struct LuxUIText: Sendable, Equatable, Decodable {
    public let key: String
    public let args: [String: LuxUITextArgument]

    public init(key: String, args: [String: LuxUITextArgument] = [:]) {
        self.key = key
        self.args = args
    }
}

public struct LuxUIControl: Sendable, Equatable, Decodable, Identifiable {
    public let controlID: Int
    public let name: String
    public let kind: String
    public let role: String
    public let slot: String
    public let visible: Bool
    public let enabled: Bool
    public let focusable: Bool
    public let pressed: Bool?
    public let expanded: Bool?
    public let labelKey: String
    public let iconToken: String
    public let valueMin: Double?
    public let valueMax: Double?
    public let valueNow: Double?
    public let valueText: LuxUIText?

    public var id: String { name }

    private enum CodingKeys: String, CodingKey {
        case controlID = "control_id"
        case name, kind, role, slot, visible, enabled, focusable, pressed, expanded
        case labelKey = "label_key"
        case iconToken = "icon_token"
        case valueMin = "value_min"
        case valueMax = "value_max"
        case valueNow = "value_now"
        case valueText = "value_text"
    }
}

public struct LuxUIControls: Sendable, Equatable, Decodable {
    public let version: UInt64
    public let items: [LuxUIControl]

    public static let empty = LuxUIControls(version: 0, items: [])

    public init(version: UInt64, items: [LuxUIControl]) {
        self.version = version
        self.items = items
    }
}

public struct LuxUIMenuNode: Sendable, Equatable, Decodable, Identifiable {
    public let id: String
    public let labelKey: String
    public let kind: String
    public let selected: Bool
    public let labelArgs: [String: LuxUITextArgument]
    public let children: [LuxUIMenuNode]

    private enum CodingKeys: String, CodingKey {
        case id, kind, selected, children
        case labelKey = "label_key"
        case labelArgs = "label_args"
    }

    public init(from decoder: Decoder) throws {
        let container = try decoder.container(keyedBy: CodingKeys.self)
        id = try container.decode(String.self, forKey: .id)
        labelKey = try container.decode(String.self, forKey: .labelKey)
        kind = try container.decode(String.self, forKey: .kind)
        selected = try container.decode(Bool.self, forKey: .selected)
        labelArgs = try container.decodeIfPresent([String: LuxUITextArgument].self, forKey: .labelArgs) ?? [:]
        children = try container.decode([LuxUIMenuNode].self, forKey: .children)
    }
}

public struct LuxUIMenu: Sendable, Equatable, Decodable {
    public let version: UInt64
    public let open: Bool
    public let path: [Int]
    public let highlighted: Int
    public let root: LuxUIMenuNode?

    public static let empty = LuxUIMenu(version: 0, open: false, path: [], highlighted: 0, root: nil)

    public init(version: UInt64, open: Bool, path: [Int], highlighted: Int, root: LuxUIMenuNode?) {
        self.version = version
        self.open = open
        self.path = path
        self.highlighted = highlighted
        self.root = root
    }

    public var currentLevel: LuxUIMenuNode? {
        var node = root
        for index in path {
            guard let current = node, current.children.indices.contains(index) else { return nil }
            node = current.children[index]
        }
        return node
    }
}

public struct LuxUIPlayhead: Sendable, Equatable, Decodable {
    public let positionMicroseconds: Int64
    public let rate: Double
    public let anchorMicroseconds: Int64

    private enum CodingKeys: String, CodingKey {
        case positionMicroseconds = "position_us"
        case rate
        case anchorMicroseconds = "anchor_us"
    }
}

public struct LuxUIScrub: Sendable, Equatable, Decodable {
    public let fraction: Double
    public let positionMicroseconds: Int64

    private enum CodingKeys: String, CodingKey {
        case fraction
        case positionMicroseconds = "position_us"
    }
}

public struct LuxUIAdMarker: Sendable, Equatable, Decodable {
    public let startMicroseconds: Int64
    public let durationMicroseconds: Int64
    public let occupies: String
    public let style: String
    public let played: Bool

    private enum CodingKeys: String, CodingKey {
        case startMicroseconds = "start_us"
        case durationMicroseconds = "duration_us"
        case occupies, style, played
    }
}

public struct LuxUISeekBar: Sendable, Equatable, Decodable {
    public let version: UInt64
    public let playhead: LuxUIPlayhead
    public let durationMicroseconds: Int64
    public let durationKnown: Bool
    public let live: Bool
    public let atLiveEdge: Bool
    public let windowMicroseconds: [Int64]
    public let bufferedMicroseconds: [[Int64]]
    public let adMarkers: [LuxUIAdMarker]
    public let scrub: LuxUIScrub?

    public static let empty = LuxUISeekBar(
        version: 0,
        playhead: LuxUIPlayhead(positionMicroseconds: 0, rate: 1, anchorMicroseconds: 0),
        durationMicroseconds: 0, durationKnown: false, live: false, atLiveEdge: false,
        windowMicroseconds: [0, 0], bufferedMicroseconds: [], adMarkers: [], scrub: nil)

    private enum CodingKeys: String, CodingKey {
        case version, playhead, live, scrub
        case durationMicroseconds = "duration_us"
        case durationKnown = "duration_known"
        case atLiveEdge = "at_live_edge"
        case windowMicroseconds = "window_us"
        case bufferedMicroseconds = "buffered_us"
        case adMarkers = "ad_markers"
    }

    public func positionMicroseconds(at nowMicroseconds: Int64) -> Int64 {
        if let scrub {
            return scrub.positionMicroseconds
        }
        let elapsed = max(0, nowMicroseconds - playhead.anchorMicroseconds)
        let advanced = Double(playhead.positionMicroseconds) + Double(elapsed) * playhead.rate
        let limit = durationKnown ? Double(durationMicroseconds) : advanced
        return Int64(max(0, min(advanced, limit)))
    }

    public var fraction: Double {
        guard durationKnown, durationMicroseconds > 0 else { return 0 }
        let position = scrub?.positionMicroseconds ?? playhead.positionMicroseconds
        return max(0, min(1, Double(position) / Double(durationMicroseconds)))
    }
}

public struct LuxUIFocusEdges: Sendable, Equatable, Decodable {
    public let id: String
    public let up: String?
    public let down: String?
    public let left: String?
    public let right: String?
}

public struct LuxUIFocus: Sendable, Equatable, Decodable {
    public let version: UInt64
    public let target: String?
    public let restore: String
    public let edges: [LuxUIFocusEdges]

    public static let empty = LuxUIFocus(version: 0, target: nil, restore: "", edges: [])

    public init(version: UInt64, target: String?, restore: String, edges: [LuxUIFocusEdges]) {
        self.version = version
        self.target = target
        self.restore = restore
        self.edges = edges
    }
}

public struct LuxUIAnnouncement: Sendable, Equatable, Decodable, Identifiable {
    public let sequence: UInt64
    public let key: String
    public let args: [String: LuxUITextArgument]
    public let politeness: String

    public var id: UInt64 { sequence }
}

public struct LuxUIAnnouncements: Sendable, Equatable, Decodable {
    public let version: UInt64
    public let queue: [LuxUIAnnouncement]

    public static let empty = LuxUIAnnouncements(version: 0, queue: [])

    public init(version: UInt64, queue: [LuxUIAnnouncement]) {
        self.version = version
        self.queue = queue
    }
}

public struct LuxUIError: Sendable, Equatable, Decodable {
    public let code: Int
    public let retryable: Bool
}

public struct LuxUIAdState: Sendable, Equatable, Decodable {
    public let active: Bool
    public let owner: String
    public let skip: String
    public let phase: String
    public let providerOwnsSkip: Bool
    public let showCountdown: Bool
    public let showPodPosition: Bool
    public let countdownSeconds: Int
    public let podIndex: Int
    public let podSize: Int

    private enum CodingKeys: String, CodingKey {
        case active, owner, skip, phase
        case providerOwnsSkip = "provider_owns_skip"
        case showCountdown = "show_countdown"
        case showPodPosition = "show_pod_position"
        case countdownSeconds = "countdown_seconds"
        case podIndex = "pod_index"
        case podSize = "pod_size"
    }
}

public struct LuxUIPictureInPictureState: Sendable, Equatable, Decodable {
    public let suspended: Bool
    public let held: Bool
    public let restore: String
    public let captionsMirrored: Bool

    private enum CodingKeys: String, CodingKey {
        case suspended, held, restore
        case captionsMirrored = "captions_mirrored"
    }
}

public struct LuxUIModes: Sendable, Equatable, Decodable {
    public let version: UInt64
    public let phase: String
    public let spinner: Bool
    public let error: LuxUIError?
    public let chromeVisible: Bool
    public let ad: LuxUIAdState
    public let presentation: String
    public let pip: LuxUIPictureInPictureState
    public let layout: String
    public let rtl: Bool
    public let videoFit: String?
    public let videoFillMode: String?
    public let videoFillColor: String?
    private let projectedControlBarDirection: Bool?

    public var controlBarRightToLeft: Bool { projectedControlBarDirection ?? false }

    public static let empty = LuxUIModes(
        version: 0, phase: "idle", spinner: false, error: nil, chromeVisible: true,
        ad: LuxUIAdState(
            active: false, owner: "ui", skip: "not_skippable", phase: "loading",
            providerOwnsSkip: false, showCountdown: false, showPodPosition: false,
            countdownSeconds: 0, podIndex: 0, podSize: 0),
        presentation: "inline",
        pip: LuxUIPictureInPictureState(suspended: false, held: false, restore: "inline", captionsMirrored: false),
        layout: "mobile", rtl: false, videoFit: nil, videoFillMode: nil, videoFillColor: nil,
        projectedControlBarDirection: false)

    private enum CodingKeys: String, CodingKey {
        case version, phase, spinner, error, ad, presentation, pip, layout, rtl
        case chromeVisible = "chrome_visible"
        case videoFit = "video_fit"
        case videoFillMode = "video_fill_mode"
        case videoFillColor = "video_fill_color"
        case projectedControlBarDirection = "control_bar_rtl"
    }
}

public struct LuxUIViewModel: Sendable, Equatable {
    public var controls = LuxUIControls.empty
    public var menu = LuxUIMenu.empty
    public var seekBar = LuxUISeekBar.empty
    public var focus = LuxUIFocus.empty
    public var announcements = LuxUIAnnouncements.empty
    public var modes = LuxUIModes.empty
    public var theme = LuxUIResolvedTheme()
    public var layout = LuxUIThemeLayout.empty
    public var progress = LuxUIProgress.empty
    public var size = LuxUISize.empty

    public init() {}

    public func control(named name: String) -> LuxUIControl? {
        controls.items.first { $0.name == name }
    }
}
