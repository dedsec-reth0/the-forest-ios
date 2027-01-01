// The controls' own icons and button shape, drawn here from scratch: no game art, no symbols of other apps.
import UIKit

enum Icons {
    /// Strokes on a 24 x 24 grid: M/L points, C curves, O circles (x y r), A arcs (x y r from to, degrees), Z.
    static let strokes: [ControlID: String] = [
        .attack: "M5.5 20.5 L14 8.5 M12 4.5 L20 10 C19.5 13 17.5 14.5 15 14 L9.5 10 Z",
        .block: "M12 3 L19 6 C19 13 16 18 12 21 C8 18 5 13 5 6 Z M12 7 L12 16.5",
        .jump: "M5 13 L12 6 L19 13 M5 19 L12 12 L19 19",
        .crouch: "M6 4 L12 10 L18 4 M6 10.5 L12 16.5 L18 10.5 M5 21 L19 21",
        .take: "M7 13 L7 7.5 M10.3 11.5 L10.3 4.5 M13.7 11.5 L13.7 4.5 M17 13 L17 7 M7 13 C7 18.5 9 20.5 12.3 20.5 C16 20.5 17 17.5 17 13 M7 15 L3.8 11.8",
        .craft: "M4.5 5 L15 5 C17.5 5.5 19 7.5 19.5 10 L15 9.5 L4.5 9.5 Z M9.5 9.5 L9.5 21",
        .rotate: "A12 12 7.5 -50 230 M17.5 2.5 L17 6.6 L12.8 6.2",
        .drop: "M12 3 L12 14 M7.5 10 L12 14.5 L16.5 10 M4 16.5 C7 21 17 21 20 16.5",
        .lighter: "M12.5 3 C13 8 18 9.5 18 15 C18 19 15 21 12 21 C9 21 6 19 6 15 C6 12.5 7.6 11 8.6 8.5 C10.4 10 12 8 12.5 3 Z",
        .bag: "M6 10 C6 5 18 5 18 10 L18 20.5 L6 20.5 Z M9 6.6 C9 2.5 15 2.5 15 6.6 M6 13.5 L18 13.5 M12 13.5 L12 16.5",
        .book: "M12 6 C9 4 6 4 3 5 L3 19 C6 18 9 18 12 20 C15 18 18 18 21 19 L21 5 C18 4 15 4 12 6 Z M12 6 L12 20",
        .pause: "M8.5 5 L8.5 19 M15.5 5 L15.5 19",
        .more: "O5 12 1.2 O12 12 1.2 O19 12 1.2",
        .rest: "M19.5 14 C13 17 7 11 10 4 C4 6 3 13 7 17.5 C11 21.5 17.5 20 19.5 14 Z",
        .map: "M3 6 L9 4 L15 6 L21 4 L21 18 L15 20 L9 18 L3 20 Z M9 4 L9 18 M15 6 L15 20",
        .utility: "O12 12 9 M16 8 L13.4 13.4 L8 16 L10.6 10.6 Z",
        .walkie: "M8 8.5 L16 8.5 L16 21 L8 21 Z M14 8.5 L14 3 M10.7 12 L13.3 12 M10.7 14.7 L13.3 14.7",
        .settings: "M4 7 L20 7 M4 12 L20 12 M4 17 L20 17 O9 7 1.8 O15 12 1.8 O8 17 1.8",
        .equip: "M7 13 L7 7.5 M10.3 11.5 L10.3 4.5 M13.7 11.5 L13.7 4.5 M17 13 L17 7 M7 13 C7 18.5 9 20.5 12.3 20.5 C16 20.5 17 17.5 17 13 M7 15 L3.8 11.8",
        .combine: "M12 4 L12 14 M7 9 L17 9 M4 17.5 L20 17.5 M6.5 21 L17.5 21",
        .batch: "M12 3.5 L20.5 8 L12 12.5 L3.5 8 Z M3.5 12 L12 16.5 L20.5 12 M3.5 16 L12 20.5 L20.5 16",
        .choose: "M5 12.5 L10 17.5 L19.5 6.5",
        .close: "M6 6 L18 18 M18 6 L6 18",
        .pointer: "M6 3.5 L18.5 13 L12.5 13.8 L9.5 19.5 Z",
    ]

    static func path(_ id: ControlID, center: CGPoint, size: CGFloat) -> CGPath {
        let p = CGMutablePath(), k = size / 24
        let s = Scanner(string: strokes[id] ?? "")
        func n() -> CGFloat { CGFloat(s.scanDouble() ?? 0) }
        func pt() -> CGPoint { let x = n(), y = n(); return .init(x: center.x + (x - 12) * k, y: center.y + (y - 12) * k) }
        while let c = s.scanCharacter() {
            switch c {
            case "M": p.move(to: pt())
            case "L": p.addLine(to: pt())
            case "C": let a = pt(), b = pt(), e = pt(); p.addCurve(to: e, control1: a, control2: b)
            case "O": let o = pt(), r = n() * k; p.addEllipse(in: .init(x: o.x - r, y: o.y - r, width: 2 * r, height: 2 * r))
            case "A":
                let o = pt(), r = n() * k, a = n() * .pi / 180, b = n() * .pi / 180
                p.move(to: .init(x: o.x + r * cos(a), y: o.y + r * sin(a)))
                p.addArc(center: o, radius: r, startAngle: a, endAngle: b, clockwise: false)
            case "Z": p.closeSubpath()
            default: break
            }
        }
        return p
    }

    /// A river pebble: a circle with a few percent of unevenness, a different one for every control.
    static func pebble(_ id: ControlID, radius: CGFloat) -> CGPath {
        let seed = CGFloat((ControlID.allCases.firstIndex(of: id) ?? 0) + 1), n = 10
        let pts = (0..<n).map { i -> CGPoint in
            let a = CGFloat(i) / CGFloat(n) * 2 * .pi
            let r = radius * (0.97 + 0.03 * sin(2 * a + seed * 1.7) + 0.018 * sin(3 * a + seed * 2.9))
            return .init(x: radius + r * cos(a), y: radius + r * sin(a))
        }
        let p = CGMutablePath()
        func at(_ i: Int) -> CGPoint { pts[(i + n) % n] }
        p.move(to: pts[0])
        for i in 0..<n {  // Catmull-Rom
            let a = at(i - 1), b = at(i), c = at(i + 1), d = at(i + 2)
            p.addCurve(to: c, control1: .init(x: b.x + (c.x - a.x) / 6, y: b.y + (c.y - a.y) / 6), control2: .init(x: c.x - (d.x - b.x) / 6, y: c.y - (d.y - b.y) / 6))
        }
        p.closeSubpath()
        return p
    }
}

enum Ink {
    static let bone = UIColor(red: 0.93, green: 0.90, blue: 0.82, alpha: 1)
    static let coal = UIColor(red: 0.07, green: 0.09, blue: 0.08, alpha: 1)
    static let ember = UIColor(red: 0.93, green: 0.45, blue: 0.16, alpha: 1)
}

func t(_ ru: String, _ en: String) -> String { Locale.preferredLanguages.first?.hasPrefix("ru") == true ? ru : en }
