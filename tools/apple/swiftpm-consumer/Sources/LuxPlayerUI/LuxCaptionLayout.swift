import CoreGraphics

struct LuxCaptionPlacement: Equatable {
    var frame: CGRect
    var clip: CGRect?
    var regionShift: CGVector
}

struct LuxCaptionLayout {
    let area: CGSize
    let lineHeight: CGFloat
    let offsetPercent: Double

    private static let maximumAvoidanceSteps = 64

    private struct Item {
        let cue: LuxCaptionDocument.Cue
        var rect: CGRect
        var home: CGPoint
        var clip: CGRect?
    }

    static func safeArea(in bounds: CGRect, insetPercent: Double) -> CGRect {
        let fraction = CGFloat(min(max(insetPercent, 0), 50) / 100)
        return bounds.insetBy(dx: bounds.width * fraction, dy: bounds.height * fraction)
    }

    func maximumSize(
        of cue: LuxCaptionDocument.Cue, flow: LuxCaptionDocument.RegionFlow?
    ) -> CGSize {
        if let flow {
            return CGSize(width: area.width * CGFloat(flow.width / 100), height: .greatestFiniteMagnitude)
        }
        if cue.isVertical {
            return CGSize(
                width: .greatestFiniteMagnitude,
                height: area.height * CGFloat((cue.box.vertical.extent ?? 100) / 100))
        }
        return CGSize(
            width: area.width * CGFloat((cue.box.horizontal.extent ?? 100) / 100),
            height: .greatestFiniteMagnitude)
    }

    func place(
        _ cues: [LuxCaptionDocument.Cue],
        sizes: [CGSize],
        flows: [LuxCaptionDocument.RegionFlow]
    ) -> [LuxCaptionPlacement] {
        var regions: [String: LuxCaptionDocument.RegionFlow] = [:]
        for flow in flows {
            regions[flow.key] = flow
        }
        var items: [Item] = []
        var placed: [Int] = []
        var stacks: [String: [Int]] = [:]
        var stackOrder: [String] = []
        for (cue, size) in zip(cues, sizes) {
            if let key = cue.regionKey, let flow = regions[key] {
                let width = area.width * CGFloat(flow.width / 100)
                if stacks[key] == nil {
                    stackOrder.append(key)
                }
                stacks[key, default: []].append(items.count)
                items.append(
                    Item(cue: cue, rect: CGRect(x: 0, y: 0, width: width, height: size.height), home: .zero))
                continue
            }
            var rect = CGRect(
                x: start(cue.box.horizontal, extent: area.width, size: size.width),
                y: start(cue.box.vertical, extent: area.height, size: size.height),
                width: size.width,
                height: size.height)
            rect.origin.x = min(max(rect.origin.x, 0), max(0, area.width - rect.width))
            rect.origin.y = min(max(rect.origin.y, 0), max(0, area.height - rect.height))
            var item = Item(cue: cue, rect: rect, home: rect.origin)
            if cue.isFlow {
                avoidOverlaps(&item, placed: placed.map { items[$0] })
                placed.append(items.count)
            }
            items.append(item)
        }
        for key in stackOrder {
            guard let flow = regions[key], let members = stacks[key] else { continue }
            stack(members, into: flow, items: &items)
        }
        let delta = offsetDelta(items)
        var shifted = Set<String>()
        return items.map { item in
            var frame = item.rect
            if item.cue.isFlow {
                frame.origin.y += delta
            }
            var shift = CGVector.zero
            if let key = item.cue.regionKey, !shifted.contains(key) {
                shifted.insert(key)
                shift = CGVector(dx: item.rect.minX - item.home.x, dy: frame.minY - item.home.y)
            }
            let clip = item.clip.map { $0.offsetBy(dx: 0, dy: delta) }
            return LuxCaptionPlacement(frame: frame, clip: clip, regionShift: shift)
        }
    }

    private func start(_ axis: LuxCaptionDocument.Axis, extent: CGFloat, size: CGFloat) -> CGFloat {
        let position =
            axis.unit == "lines"
            ? CGFloat(axis.offset) * lineHeight
            : extent * CGFloat(axis.offset) / 100
        if axis.from == "end" {
            return extent - position - size
        }
        let anchor: CGFloat =
            switch axis.anchor {
            case "centre": 0.5
            case "end": 1
            default: 0
            }
        return position - size * anchor
    }

    private func stack(
        _ members: [Int], into flow: LuxCaptionDocument.RegionFlow, items: inout [Item]
    ) {
        let region = CGRect(
            x: area.width * CGFloat(flow.x / 100),
            y: area.height * CGFloat(flow.y / 100),
            width: area.width * CGFloat(flow.width / 100),
            height: area.height * CGFloat(flow.height / 100))
        var bottom = region.maxY
        for index in members.reversed() {
            items[index].rect.origin = CGPoint(x: region.minX, y: bottom - items[index].rect.height)
            items[index].home = items[index].rect.origin
            items[index].clip = region
            bottom -= items[index].rect.height
        }
    }

    private func blocker(of rect: CGRect, for cue: LuxCaptionDocument.Cue, in placed: [Item]) -> Item? {
        placed.first { other in
            let sameGroup = cue.region == nil || other.cue.region == nil || cue.region == other.cue.region
            return sameGroup && rect.minX < other.rect.maxX && other.rect.minX < rect.maxX
                && rect.minY < other.rect.maxY && other.rect.minY < rect.maxY
        }
    }

    private func avoidOverlaps(_ item: inout Item, placed: [Item]) {
        guard blocker(of: item.rect, for: item.cue, in: placed) != nil else { return }
        let cue = item.cue
        let vertical = cue.isVertical
        let towardStart =
            vertical
            ? cue.writingMode == "vertical_rl"
            : cue.box.vertical.from == "end" || cue.box.vertical.anchor == "end"
        let high =
            vertical
            ? max(0, area.width - item.rect.width)
            : max(0, area.height - item.rect.height)
        let start = item.rect
        func search(towardLow: Bool) -> CGRect? {
            var candidate = start
            for _ in 0..<Self.maximumAvoidanceSteps {
                guard let other = blocker(of: candidate, for: cue, in: placed) else { return candidate }
                let target: CGFloat
                if vertical {
                    target = towardLow ? other.rect.minX - candidate.width : other.rect.maxX
                } else {
                    target = towardLow ? other.rect.minY - candidate.height : other.rect.maxY
                }
                let clamped = min(max(target, 0), high)
                if clamped == (vertical ? candidate.minX : candidate.minY) {
                    return nil
                }
                if vertical {
                    candidate.origin.x = clamped
                } else {
                    candidate.origin.y = clamped
                }
            }
            return nil
        }
        if let found = search(towardLow: towardStart) ?? search(towardLow: !towardStart) {
            item.rect = found
        }
    }

    private func offsetDelta(_ items: [Item]) -> CGFloat {
        guard offsetPercent != 0, offsetPercent >= -50, offsetPercent <= 50 else { return 0 }
        let flow = items.filter(\.cue.isFlow)
        guard let top = flow.map(\.rect.minY).min(), let bottom = flow.map(\.rect.maxY).max() else { return 0 }
        let requested = area.height * CGFloat(offsetPercent) / 100
        let topDelta = -top
        let bottomDelta = area.height - bottom
        if topDelta <= bottomDelta {
            return min(max(requested, topDelta), bottomDelta)
        }
        return min(max(requested, min(0, bottomDelta)), max(0, topDelta))
    }
}
