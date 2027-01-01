// The launcher's own picture: a height map of an invented hill. The download lights its lines from the foot to the top.
import SwiftUI

struct Contours: View {
    var fraction: Double
    static let levels = 14

    var body: some View {
        GeometryReader { g in
            ContourLines(size: g.size, fraction: fraction)
        }
        .ignoresSafeArea()
        .accessibilityHidden(true)
    }
}

private struct ContourLines: View {
    let size: CGSize
    let fraction: Double
    @State private var lines: [Path] = []

    var body: some View {
        ZStack {
            ForEach(lines.indices, id: \.self) { i in
                let width = i % 4 == 0 ? 1.6 : 0.9
                let lit = min(max(fraction * Double(Contours.levels) - Double(i), 0), 1)
                lines[i].stroke(Palette.line, lineWidth: width)
                lines[i].stroke(Palette.ember.opacity(lit), lineWidth: width + 0.4)
            }
        }
        .frame(width: size.width, height: size.height)
        .mask { clearing }
        .onChange(of: size, initial: true) { lines = Self.make(size) }
    }

    /// The lines fade where the words are: above and below on an upright screen, on the left when it lies on its side.
    private var clearing: some View {
        let upright = size.height > size.width
        func stop(_ opacity: Double, _ at: Double) -> Gradient.Stop { .init(color: .black.opacity(opacity), location: at) }
        return LinearGradient(stops: upright ? [stop(0.12, 0.15), stop(1, 0.24), stop(1, 0.54), stop(0.12, 0.66)] : [stop(0.12, 0.50), stop(1, 0.70)],
                              startPoint: upright ? .top : .leading, endPoint: upright ? .bottom : .trailing)
    }

    /// Height 0...1: one summit above the middle, a lower one beside it, and gentle waves.
    private static func height(_ x: Double, _ y: Double, aspect: Double) -> Double {
        func hill(_ cx: Double, _ cy: Double, _ r: Double) -> Double {
            let dx = (x - cx) * min(aspect, 1) , dy = (y - cy) / max(aspect, 1) * 1.0
            return exp(-(dx * dx + dy * dy) / (r * r))
        }
        let waves = sin(x * 9 + sin(y * 6) * 1.4) * 0.045 + cos(y * 13 - x * 5) * 0.035 + sin((x + y) * 21) * 0.012
        return hill(0.60, 0.30, 0.23) * 0.86 + hill(0.20, 0.52, 0.17) * 0.42 + hill(0.92, 0.72, 0.16) * 0.30 + waves + 0.03
    }

    private static func make(_ size: CGSize) -> [Path] {
        guard size.width > 0, size.height > 0 else { return [] }
        let step = 7.0, w = Int(size.width / step) + 2, h = Int(size.height / step) + 2
        let aspect = size.width / size.height
        var z = [Double](repeating: 0, count: w * h)
        for j in 0..<h { for i in 0..<w {
            z[j * w + i] = height(Double(i) * step / size.width, Double(j) * step / size.height, aspect: aspect)
        } }
        return (0..<Contours.levels).map { n in
            let level = 0.05 + Double(n) * 0.062
            var path = Path()
            for j in 0..<h - 1 { for i in 0..<w - 1 {
                let c = [z[j * w + i], z[j * w + i + 1], z[(j + 1) * w + i + 1], z[(j + 1) * w + i]]
                let corner = [(0.0, 0.0), (1.0, 0.0), (1.0, 1.0), (0.0, 1.0)]
                var points: [CGPoint] = []
                for e in 0..<4 {
                    let a = c[e], b = c[(e + 1) % 4]
                    guard (a < level) != (b < level) else { continue }
                    let t = (level - a) / (b - a), p = corner[e], q = corner[(e + 1) % 4]
                    points.append(CGPoint(x: (Double(i) + p.0 + (q.0 - p.0) * t) * step, y: (Double(j) + p.1 + (q.1 - p.1) * t) * step))
                }
                for k in stride(from: 0, to: points.count - 1, by: 2) { path.move(to: points[k]); path.addLine(to: points[k + 1]) }
            } }
            return path
        }
    }
}

enum Palette {
    static let night = Color(red: 0.043, green: 0.078, blue: 0.075)
    static let line = Color(red: 0.36, green: 0.50, blue: 0.46).opacity(0.38)
    static let ember = Color(red: 1.0, green: 0.62, blue: 0.29)
    static let text = Color(red: 0.93, green: 0.95, blue: 0.92)
    static let quiet = Color(red: 0.66, green: 0.74, blue: 0.70)
}
