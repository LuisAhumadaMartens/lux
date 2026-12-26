import SwiftUI

struct LuxUIThemeDrawingView: View {
    let drawing: LuxUIThemeDrawing
    let currentColor: CGColor
    var tokens: LuxUIResolvedTheme = LuxUIResolvedTheme()
    var stretches = false

    var body: some View {
        Canvas { context, size in
            LuxUIThemePainter(drawing: drawing, currentColor: currentColor, theme: tokens)
                .paint(in: &context, size: size, stretches: stretches)
        }
        .environment(\.layoutDirection, .leftToRight)
        .accessibilityHidden(true)
    }
}

struct LuxUIThemePaint: Equatable {
    var fill = "currentColor"
    var stroke = "none"
    var fillRule = "nonzero"
    var clipRule = "nonzero"
    var fillOpacity = 1.0
    var strokeOpacity = 1.0
    var lineWidth = 1.0
    var miterLimit = 4.0
    var dashOffset = 0.0
    var cap = CGLineCap.butt
    var join = CGLineJoin.miter
    var dashes: [CGFloat] = []

    func inheriting(_ attributes: [String: String]) -> LuxUIThemePaint {
        var paint = self
        paint.fill = attributes["fill"] ?? paint.fill
        paint.stroke = attributes["stroke"] ?? paint.stroke
        paint.fillRule = attributes["fill-rule"] ?? paint.fillRule
        paint.clipRule = attributes["clip-rule"] ?? paint.clipRule
        paint.fillOpacity = Self.number(attributes["fill-opacity"]) ?? paint.fillOpacity
        paint.strokeOpacity = Self.number(attributes["stroke-opacity"]) ?? paint.strokeOpacity
        paint.lineWidth = Self.number(attributes["stroke-width"]) ?? paint.lineWidth
        paint.miterLimit = Self.number(attributes["stroke-miterlimit"]) ?? paint.miterLimit
        paint.dashOffset = Self.number(attributes["stroke-dashoffset"]) ?? paint.dashOffset
        switch attributes["stroke-linecap"] {
        case "round": paint.cap = .round
        case "square": paint.cap = .square
        case "butt": paint.cap = .butt
        default: break
        }
        switch attributes["stroke-linejoin"] {
        case "round": paint.join = .round
        case "bevel": paint.join = .bevel
        case "miter": paint.join = .miter
        default: break
        }
        if let dashes = attributes["stroke-dasharray"] {
            var values = dashes == "none" ? [] : Self.numbers(dashes).map { CGFloat($0) }
            if values.count % 2 == 1 {
                values += values
            }
            paint.dashes = values.allSatisfy { $0 == 0 } ? [] : values
        }
        return paint
    }

    static func number(_ text: String?) -> Double? {
        guard let text else { return nil }
        if text.hasSuffix("%") {
            return Double(text.dropLast()).map { $0 / 100 }
        }
        return Double(text)
    }

    static func numbers(_ text: String) -> [Double] {
        text.split(whereSeparator: { $0 == " " || $0 == "," || $0.isNewline || $0 == "\t" })
            .compactMap { Double($0) }
    }
}

struct LuxUIThemePainter {
    let drawing: LuxUIThemeDrawing
    let currentColor: CGColor
    let theme: LuxUIResolvedTheme

    private static let maximumDepth = 32
    private static let spreadPeriods = 8
    private static let maximumClipVisits = 256

    private var children: [[Int]] {
        var children = [[Int]](repeating: [], count: drawing.nodes.count)
        for (index, node) in drawing.nodes.enumerated() {
            if let parent = node.parent, drawing.nodes.indices.contains(parent), parent < index {
                children[parent].append(index)
            }
        }
        return children
    }

    private var identifiers: [String: Int] {
        var identifiers: [String: Int] = [:]
        for (index, node) in drawing.nodes.enumerated() {
            if let identifier = node.attributes["id"] {
                identifiers[identifier] = index
            }
        }
        return identifiers
    }

    func paint(in context: inout GraphicsContext, size: CGSize, stretches: Bool) {
        let box = drawing.viewBox
        var scaleX = size.width / box.width
        var scaleY = size.height / box.height
        if !stretches {
            scaleX = min(scaleX, scaleY)
            scaleY = scaleX
        }
        var scene = context
        scene.translateBy(x: (size.width - box.width * scaleX) / 2, y: (size.height - box.height * scaleY) / 2)
        scene.scaleBy(x: scaleX, y: scaleY)
        scene.translateBy(x: -box.minX, y: -box.minY)
        let tree = children
        let names = identifiers
        for (index, node) in drawing.nodes.enumerated() where node.parent == nil {
            render(index, inherited: LuxUIThemePaint(), in: scene, tree: tree, names: names, depth: 0)
        }
    }

    static func path(_ commands: [LuxUIPathCommand]) -> Path {
        var path = Path()
        for command in commands {
            switch command {
            case .move(let point): path.move(to: point)
            case .line(let point): path.addLine(to: point)
            case .cubic(let first, let second, let end): path.addCurve(to: end, control1: first, control2: second)
            case .close: path.closeSubpath()
            }
        }
        return path
    }

    private static func isShape(_ element: String) -> Bool {
        ["path", "rect", "circle", "ellipse", "line", "polyline", "polygon"].contains(element)
    }

    private static func isHidden(_ element: String) -> Bool {
        ["defs", "clipPath", "linearGradient", "radialGradient", "stop"].contains(element)
    }

    private func render(
        _ index: Int, inherited: LuxUIThemePaint, in context: GraphicsContext, tree: [[Int]],
        names: [String: Int], depth: Int
    ) {
        let node = drawing.nodes[index]
        guard depth <= Self.maximumDepth, !Self.isHidden(node.element) else { return }
        let paint = inherited.inheriting(node.attributes)
        let opacity = min(1, max(0, LuxUIThemePaint.number(node.attributes["opacity"]) ?? 1))
        let clip = reference(node.attributes["clip-path"], names: names)
        let draw: (GraphicsContext) -> Void = { target in
            var target = target
            if let clip {
                apply(
                    clip: clip, to: &target, bounds: bounds(index, tree: tree, depth: 0), tree: tree,
                    names: names, depth: 0)
            }
            if Self.isShape(node.element) {
                shape(node, paint: paint, in: target, names: names, tree: tree)
            } else {
                for child in tree[index] {
                    render(child, inherited: paint, in: target, tree: tree, names: names, depth: depth + 1)
                }
            }
        }
        if opacity < 1 || clip != nil {
            var layered = context
            layered.opacity *= opacity
            layered.drawLayer { layer in draw(layer) }
        } else {
            draw(context)
        }
    }

    private func bounds(_ index: Int, tree: [[Int]], depth: Int) -> CGRect {
        let node = drawing.nodes[index]
        if Self.isShape(node.element) {
            return Self.path(node.commands).cgPath.boundingBoxOfPath
        }
        guard depth <= Self.maximumDepth, !Self.isHidden(node.element) else { return .null }
        return tree[index].reduce(CGRect.null) { $0.union(bounds($1, tree: tree, depth: depth + 1)) }
    }

    private func apply(
        clip: Int, to context: inout GraphicsContext, bounds: CGRect, tree: [[Int]], names: [String: Int],
        depth: Int
    ) {
        var budget = Self.maximumClipVisits
        if let region = region(clip: clip, bounds: bounds, tree: tree, names: names, depth: depth, budget: &budget) {
            context.clip(to: Path(region))
        }
    }

    private func region(
        clip: Int, bounds: CGRect, tree: [[Int]], names: [String: Int], depth: Int, budget: inout Int
    ) -> CGPath? {
        let node = drawing.nodes[clip]
        guard depth <= Self.maximumDepth, node.element == "clipPath" else { return nil }
        var region = CGMutablePath() as CGPath
        guard budget > 0 else { return region }
        budget -= 1
        var transform = CGAffineTransform.identity
        if node.attributes["clipPathUnits"] == "objectBoundingBox" {
            guard !bounds.isNull, bounds.width > 0, bounds.height > 0 else { return region }
            transform = CGAffineTransform(a: bounds.width, b: 0, c: 0, d: bounds.height, tx: bounds.minX, ty: bounds.minY)
        }
        let inherited = LuxUIThemePaint().inheriting(node.attributes)
        for child in tree[clip] where Self.isShape(drawing.nodes[child].element) {
            let shape = drawing.nodes[child]
            let paint = inherited.inheriting(shape.attributes)
            let path = Self.path(shape.commands).cgPath
            var outline = path.normalized(using: paint.clipRule == "evenodd" ? .evenOdd : .winding)
            if let nested = reference(shape.attributes["clip-path"], names: names),
                let limit = self.region(
                    clip: nested, bounds: path.boundingBoxOfPath, tree: tree, names: names, depth: depth + 1,
                    budget: &budget)
            {
                outline = outline.intersection(limit, using: .winding)
            }
            region = region.union(Path(outline).applying(transform).cgPath, using: .winding)
        }
        if let outer = reference(node.attributes["clip-path"], names: names),
            let limit = self.region(
                clip: outer, bounds: bounds, tree: tree, names: names, depth: depth + 1, budget: &budget)
        {
            region = region.intersection(limit, using: .winding)
        }
        return region
    }

    private func reference(_ value: String?, names: [String: Int]) -> Int? {
        guard let value, value.hasPrefix("url(#"), value.hasSuffix(")") else { return nil }
        return names[String(value.dropFirst(5).dropLast())]
    }

    private func tokenColor(_ attributes: [String: String]) -> CGColor? {
        guard let name = attributes["data-token"], let token = theme.tokens[name],
              case .color(let color) = token.value else { return nil }
        return color.cgColor
    }

    private func shape(
        _ node: LuxUIThemeNode, paint: LuxUIThemePaint, in context: GraphicsContext, names: [String: Int],
        tree: [[Int]]
    ) {
        let path = Self.path(node.commands)
        guard !path.isEmpty else { return }
        let box = path.cgPath.boundingBoxOfPath
        let color = tokenColor(node.attributes)
        if paint.fill != "none" {
            let style = FillStyle(eoFill: paint.fillRule == "evenodd")
            draw(
                paint.fill, override: color, opacity: paint.fillOpacity, path: path, style: style, box: box,
                in: context, names: names, tree: tree)
        }
        if paint.stroke != "none" {
            let stroke = StrokeStyle(
                lineWidth: paint.lineWidth, lineCap: paint.cap, lineJoin: paint.join, miterLimit: paint.miterLimit,
                dash: paint.dashes, dashPhase: paint.dashOffset)
            draw(
                paint.stroke, override: color, opacity: paint.strokeOpacity, path: path.strokedPath(stroke),
                style: FillStyle(), box: box, in: context, names: names, tree: tree)
        }
    }

    private func draw(
        _ paint: String, override: CGColor?, opacity: Double, path: Path, style: FillStyle, box: CGRect,
        in context: GraphicsContext, names: [String: Int], tree: [[Int]]
    ) {
        var target = context
        target.opacity *= min(1, max(0, opacity))
        if let gradient = reference(paint, names: names) {
            fill(path, style: style, gradient: gradient, box: box, in: target, tree: tree)
        } else if paint == "currentColor" {
            target.fill(path, with: .color(Color(cgColor: override ?? currentColor)), style: style)
        }
    }

    private func stops(_ index: Int, tree: [[Int]]) -> [Gradient.Stop] {
        var previous = 0.0
        return tree[index].compactMap { child in
            let node = drawing.nodes[child]
            guard node.element == "stop" else { return nil }
            let offset = min(1, max(previous, LuxUIThemePaint.number(node.attributes["offset"]) ?? 0))
            previous = offset
            let alpha = min(1, max(0, LuxUIThemePaint.number(node.attributes["stop-opacity"]) ?? 1))
            let base = tokenColor(node.attributes) ?? currentColor
            return Gradient.Stop(
                color: Color(cgColor: base.copy(alpha: base.alpha * alpha) ?? base), location: offset)
        }
    }

    private static func padded(_ stops: [Gradient.Stop]) -> [Gradient.Stop] {
        var full = stops
        if let first = stops.first, first.location > 0 {
            full.insert(Gradient.Stop(color: first.color, location: 0), at: 0)
        }
        if let last = stops.last, last.location < 1 {
            full.append(Gradient.Stop(color: last.color, location: 1))
        }
        return full
    }

    private static func spread(_ stops: [Gradient.Stop], method: String?) -> (stops: [Gradient.Stop], periods: Int) {
        guard method == "repeat" || method == "reflect" else {
            return (stops, 1)
        }
        let full = padded(stops)
        var repeated: [Gradient.Stop] = []
        for period in 0..<spreadPeriods {
            let mirrored = method == "reflect" && period % 2 == 1
            for stop in mirrored ? Array(full.reversed()) : full {
                let location = mirrored ? 1 - stop.location : stop.location
                repeated.append(Gradient.Stop(
                    color: stop.color, location: (Double(period) + location) / Double(spreadPeriods)))
            }
        }
        return (repeated, spreadPeriods)
    }

    private func fill(
        _ path: Path, style: FillStyle, gradient index: Int, box: CGRect, in context: GraphicsContext,
        tree: [[Int]]
    ) {
        let node = drawing.nodes[index]
        let attributes = node.attributes
        let base = stops(index, tree: tree)
        guard let solid = base.last else { return }
        var target = context
        target.clip(to: path, style: style)
        let objectUnits = attributes["gradientUnits"] != "userSpaceOnUse"
        let view = drawing.viewBox
        if objectUnits {
            guard box.width > 0, box.height > 0 else {
                target.fill(path, with: .color(solid.color))
                return
            }
            target.concatenate(CGAffineTransform(a: box.width, b: 0, c: 0, d: box.height, tx: box.minX, ty: box.minY))
        }
        let cover: CGRect =
            objectUnits
            ? CGRect(x: -1, y: -1, width: 3, height: 3)
            : view.insetBy(dx: -view.width, dy: -view.height)
        func length(_ name: String, _ fallback: Double, origin: CGFloat, extent: CGFloat) -> Double {
            guard let text = attributes[name], let value = LuxUIThemePaint.number(text) else {
                return objectUnits ? fallback : Double(origin) + fallback * Double(extent)
            }
            if !objectUnits, text.hasSuffix("%") {
                return Double(origin) + value * Double(extent)
            }
            return value
        }
        let method = attributes["spreadMethod"]
        if node.element == "linearGradient" {
            let start = CGPoint(
                x: length("x1", 0, origin: view.minX, extent: view.width),
                y: length("y1", 0, origin: view.minY, extent: view.height))
            let end = CGPoint(
                x: length("x2", 1, origin: view.minX, extent: view.width),
                y: length("y2", 0, origin: view.minY, extent: view.height))
            if start == end {
                target.fill(Path(cover), with: .color(solid.color))
                return
            }
            let options: GraphicsContext.GradientOptions =
                method == "repeat" ? .repeat : method == "reflect" ? .mirror : []
            target.fill(
                Path(cover),
                with: .linearGradient(
                    Gradient(stops: options.isEmpty ? base : Self.padded(base)), startPoint: start, endPoint: end,
                    options: options))
            return
        }
        let (stops, periods) = Self.spread(base, method: method)
        let reach = CGFloat(periods)
        let diagonal = (Double(view.width * view.width + view.height * view.height) / 2).squareRoot()
        let centre = CGPoint(
            x: length("cx", 0.5, origin: view.minX, extent: view.width),
            y: length("cy", 0.5, origin: view.minY, extent: view.height))
        let radius = length("r", 0.5, origin: 0, extent: CGFloat(diagonal))
        let focus = CGPoint(
            x: attributes["fx"] == nil ? Double(centre.x) : length("fx", 0.5, origin: view.minX, extent: view.width),
            y: attributes["fy"] == nil ? Double(centre.y) : length("fy", 0.5, origin: view.minY, extent: view.height))
        let inner = attributes["fr"] == nil ? 0 : length("fr", 0, origin: 0, extent: CGFloat(diagonal))
        let end = CGPoint(
            x: focus.x + (centre.x - focus.x) * reach, y: focus.y + (centre.y - focus.y) * reach)
        let outer = inner + (radius - inner) * Double(reach)
        let colors = stops.map { $0.color.cgColor ?? currentColor }
        let locations = stops.map { CGFloat($0.location) }
        guard let shading = CGGradient(
            colorsSpace: CGColorSpace(name: CGColorSpace.extendedSRGB), colors: colors as CFArray,
            locations: locations)
        else { return }
        target.withCGContext { graphics in
            graphics.drawRadialGradient(
                shading, startCenter: focus, startRadius: CGFloat(inner), endCenter: end,
                endRadius: CGFloat(outer), options: [.drawsBeforeStartLocation, .drawsAfterEndLocation])
        }
    }
}
