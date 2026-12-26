import CoreGraphics
import Foundation

struct LuxCaptionMotion {
    private var start = CGVector.zero
    private(set) var target: CGVector = .zero
    private var movedAt: TimeInterval?
    private var relaxingAt: TimeInterval?
    private var initialised = false

    static func overlaps(_ lhs: CGRect, _ rhs: CGRect) -> Bool {
        !lhs.isEmpty && !rhs.isEmpty && lhs.minX < rhs.maxX && lhs.maxX > rhs.minX
            && lhs.minY < rhs.maxY && lhs.maxY > rhs.minY
    }

    static func destination(home: CGRect, safe: CGRect, occupied: [CGRect]) -> CGVector {
        guard occupied.contains(where: { overlaps(home, $0) }) else { return .zero }
        let lastX = safe.maxX - home.width
        let lastY = safe.maxY - home.height
        guard safe.minX <= lastX, safe.minY <= lastY else { return .zero }
        let obstacles = occupied.filter { !$0.isEmpty }.sorted { $0.minY < $1.minY }
        var columns = Set([safe.minX, home.minX, lastX])
        for rect in obstacles {
            columns.insert(rect.minX - home.width)
            columns.insert(rect.maxX)
        }
        var best = CGVector.zero
        var distance = CGFloat.infinity
        func consider(x: CGFloat, y: CGFloat) {
            let delta = CGVector(dx: x - home.minX, dy: y - home.minY)
            let squared = delta.dx * delta.dx + delta.dy * delta.dy
            if (squared, delta.dy, delta.dx) < (distance, best.dy, best.dx) {
                best = delta
                distance = squared
            }
        }
        for x in columns where x >= safe.minX && x <= lastX {
            var low = safe.minY
            for rect in obstacles where x > rect.minX - home.width && x < rect.maxX {
                let high = min(lastY, rect.minY - home.height)
                if low <= high { consider(x: x, y: min(max(home.minY, low), high)) }
                low = max(low, rect.maxY)
                if low > lastY { break }
            }
            if low <= lastY { consider(x: x, y: min(max(home.minY, low), lastY)) }
        }
        return best
    }

    private func sample(at time: TimeInterval) -> CGVector {
        guard let movedAt else { return target }
        let t = max(0, 1 - max(0, time - movedAt) / 0.135)
        let remaining = CGFloat(t * t * t)
        return CGVector(dx: target.dx + (start.dx - target.dx) * remaining,
                        dy: target.dy + (start.dy - target.dy) * remaining)
    }

    var active: Bool { movedAt != nil || relaxingAt != nil }

    mutating func update(
        home: CGRect, safe: CGRect, occupied: [CGRect], now: TimeInterval, reducedMotion: Bool
    ) -> CGVector {
        var desired = Self.destination(home: home, safe: safe, occupied: occupied)
        let old = home.offsetBy(dx: target.dx, dy: target.dy)
        let oldClear = safe.contains(old) && !occupied.contains(where: { Self.overlaps(old, $0) })
        var relaxing = false
        if initialised && desired != target && oldClear {
            let dx = desired.dx - target.dx
            let dy = desired.dy - target.dy
            if desired != .zero && dx * dx + dy * dy <= 1 {
                desired = target
            } else {
                relaxing = true
            }
        }
        if relaxing {
            let since = relaxingAt ?? now
            relaxingAt = since
            if now < since + 0.100 { desired = target }
        } else {
            relaxingAt = nil
        }
        if desired != target {
            start = sample(at: now)
            movedAt = now
            target = desired
        }
        if !initialised || reducedMotion || movedAt.map({ now >= $0 + 0.135 }) == true {
            movedAt = nil
        }
        initialised = true
        let offset = sample(at: now)
        let x = min(max(home.minX + offset.dx, safe.minX), max(safe.minX, safe.maxX - home.width))
        let y = min(max(home.minY + offset.dy, safe.minY), max(safe.minY, safe.maxY - home.height))
        return CGVector(dx: x - home.minX, dy: y - home.minY)
    }
}
