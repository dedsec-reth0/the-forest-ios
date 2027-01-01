// swiftc Layout.swift tests/main.swift: the layout and the key logic, without a phone.
import CoreGraphics
import Foundation
var failed = 0
func check(_ ok: Bool, _ what: @autoclosure () -> String) { if !ok { failed += 1; print("FAIL", what()) } }

// iPhone 16 Pro Max on its side: 956 x 440 points, 62 at both ends, 21 at the bottom. And the smallest supported iPhones.
let screens: [(String, CGRect)] = [("16 Pro Max", .init(x: 62, y: 0, width: 832, height: 419)), ("16 Pro", .init(x: 62, y: 0, width: 750, height: 381)), ("SE", .init(x: 0, y: 0, width: 667, height: 375))]
for (name, safe) in screens {
    for size in [0.8, 1, 1.15] as [CGFloat] where name == "16 Pro Max" || size <= 1 {
        for left in [false, true] {
            var s = ControlSettings(); s.size = size; s.leftHanded = left
            for m in Mode.allCases {
                let all = controlSpecs.filter { $0.modes.contains(m) }.map { place($0, in: safe, s) }
                for (i, a) in all.enumerated() {
                    check(safe.insetBy(dx: -0.01, dy: -0.01).contains(CGRect(x: a.center.x - a.radius, y: a.center.y - a.radius, width: 2 * a.radius, height: 2 * a.radius)), "\(name) \(size) \(m): \(a.spec.id) outside")
                    check(a.radius * 2 >= 32, "\(a.spec.id) is too small for a finger")
                    check(hit(a.center, all) == a.spec.id, "\(name) \(size) \(m): \(a.spec.id) cannot be pressed")
                    for b in all[(i + 1)...] {
                        let gap = hypot(a.center.x - b.center.x, a.center.y - b.center.y) - a.radius - b.radius
                        check(gap >= 0, "\(name) \(size) \(left ? "left " : "")\(m): \(a.spec.id) and \(b.spec.id) overlap by \(-gap)")
                    }
                }
            }
        }
    }
}
// The game's gauge stays in sight on the target phone (measured in the game at the phone's shape, on the Mac)
do {
    let full = CGRect(x: 0, y: 0, width: 956, height: 440), c = CGPoint(x: full.maxX - gauge.right * 440, y: full.maxY - gauge.bottom * 440)
    for s in controlSpecs where s.id != .pointer {
        let p = place(s, in: screens[0].1, .init())
        check(hypot(p.center.x - c.x, p.center.y - c.y) >= p.radius + gauge.radius * 440, "\(s.id) covers the gauge")
    }
}
// The stick
check(stickKeys(.zero).isEmpty && stickKeys(.init(x: 0.1, y: 0.1)).isEmpty, "dead zone")
check(stickKeys(.init(x: 0, y: -0.8)) == [.forward], "forward")
check(stickKeys(.init(x: 0.7, y: -0.7)) == [.forward, .right], "diagonal")
check(stickKeys(.init(x: 0, y: -1.4)) == [.forward, .run], "run")
// Quick taps reach the game as separate, long enough presses
var clock = 0.0; var queue: [(Double, () -> Void)] = []; var log: [(Double, Binding, Bool)] = []
let o = Outbox(); o.now = { clock }; o.later = { queue.append((clock + $0, $1)) }; o.emit = { log.append((clock, $0, $1)) }
func run() { while let i = queue.indices.min(by: { queue[$0].0 < queue[$1].0 }) { let q = queue.remove(at: i); clock = q.0; q.1() } }
let e = Binding.key(0x45, 0x12)
o.set(e, true); clock = 0.01; o.set(e, false); clock = 0.02; o.set(e, true); clock = 0.03; o.set(e, false); run()
check(log.map(\.2) == [true, false, true, false], "order \(log)")
check(log[1].0 - log[0].0 >= 0.099 && log[2].0 - log[1].0 >= 0.059 && log[3].0 - log[2].0 >= 0.099, "spacing \(log)")
log = []; clock = 10; o.tap(.mouse(0), delay: 0.09); run()
check(log.count == 2 && log[0].0 >= 10.089, "delayed click \(log)")
log = []; clock = 20; o.set(e, true); o.set(.run, true); clock = 21; o.releaseAll(); run()
check(o.down.isEmpty && log.filter { !$0.2 }.count == 2, "release all")
// Settings survive a save
let d = UserDefaults(suiteName: "forest.controls.test")!; var s = ControlSettings(); s.overrides["jump"] = .init(dx: -20, dy: 5, scale: 1.3, hidden: true); s.save(d)
check(ControlSettings.load(d) == s, "settings"); d.removePersistentDomain(forName: "forest.controls.test")
print(failed == 0 ? "controls: all checks passed" : "controls: \(failed) failed"); exit(failed == 0 ? 0 : 1)
