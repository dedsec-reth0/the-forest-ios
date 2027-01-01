// Fingers on the real overlay, without a phone or the Simulator: the UIKit code built for Mac Catalyst, no window, touches made
// here. Checks what the port would receive through ForestTouch.h.
import UIKit

var events: [String] = [], context: Int32 = 2
@_cdecl("forest_touch_key") public func tKey(_ vk: Int32, _ s: Int32, _ d: Int32) { events.append("k\(vk)" + (d != 0 ? "+" : "-")) }
@_cdecl("forest_touch_button") public func tButton(_ b: Int32, _ d: Int32) { events.append("m\(b)" + (d != 0 ? "+" : "-")) }
@_cdecl("forest_touch_look") public func tLook(_ x: Int32, _ y: Int32) { events.append("look \(x) \(y)") }
@_cdecl("forest_touch_pointer") public func tPointer(_ x: Double, _ y: Double) { events.append(String(format: "p %.2f %.2f", x, y)) }
@_cdecl("forest_touch_wheel") public func tWheel(_ n: Int32) { events.append("wheel \(n)") }
var tools: Int32 = -1
@_cdecl("forest_touch_tools") public func tTools(_ ask: Int32) -> Int32 { tools }
@_cdecl("forest_touch_context") public func tContext() -> Int32 { context }

final class FakeTouch: UITouch {
    var p = CGPoint.zero
    override func location(in view: UIView?) -> CGPoint { p }
}

@main struct Tests {
    @MainActor static var failed = 0
    @MainActor static func main() {
        // Settings of this test only: load() starts from what is saved.
        UserDefaults.standard.removeObject(forKey: ControlSettings.key)
        defer { UserDefaults.standard.removeObject(forKey: ControlSettings.key) }
        let c = TouchControls(frame: .init(x: 0, y: 0, width: 956, height: 440))
        let safe = CGRect(x: 62, y: 0, width: 832, height: 419)
        c.fixedInsets = .init(top: 0, left: 62, bottom: 21, right: 62)
        c.settings.haptics = false
        func wait(_ t: Double = 0.4) { RunLoop.main.run(until: Date().addingTimeInterval(t)); c.layoutIfNeeded() }
        func screen(_ n: Int32) { context = n; wait(); events = [] }
        func at(_ id: ControlID) -> CGPoint { place(specByID[id]!, in: safe, c.settings).center }
        func down(_ p: CGPoint) -> FakeTouch { let t = FakeTouch(); t.p = p; c.touchesBegan([t], with: nil); return t }
        func move(_ t: FakeTouch, _ p: CGPoint) { t.p = p; c.touchesMoved([t], with: nil) }
        func up(_ t: FakeTouch) { c.touchesEnded([t], with: nil) }
        func tap(_ p: CGPoint) { up(down(p)); wait() }
        func expect(_ what: String, _ want: [String]) {
            if events != want { failed += 1; print("FAIL \(what): \(events), want \(want)") }
            events = []
        }

        screen(2)
        for (id, key) in [(ControlID.take, "k69"), (.craft, "k67"), (.jump, "k32"), (.attack, "m0"), (.block, "m1"), (.slot3, "k51"), (.rotate, "k82"), (.drop, "k71"), (.lighter, "k76"), (.bag, "k73"), (.book, "k66"), (.pause, "k27")] {
            tap(at(id)); expect("tap \(id)", [key + "+", key + "-"])
        }
        tap(at(.crouch)); expect("crouch stays down", ["k17+"])
        tap(at(.crouch)); expect("crouch lets go", ["k17-"])

        // The second row: open it, press, and it closes. With and without an answer about what the player owns.
        for n: Int32 in [-1, 0, 15] {
            tools = n
            for (id, key) in [(ControlID.map, "k77"), (.utility, "k80"), (.walkie, "k81"), (.rest, "k90")] {
                tap(at(id)); events = []  // closed: this only turns the camera
                tap(at(.more)); tap(at(id)); if id == .rest { expect("sleep is held", ["k90+"]); wait(1) ; expect("sleep ends", ["k90-"]) } else { expect("More, \(id)", [key + "+", key + "-"]) }
            }
        }
        tap(at(.more)); tap(at(.settings)); expect("setup presses no key", [])
        if let p = c.subviews.last as? SettingsPanel { p.removeFromSuperview() } else { failed += 1; print("FAIL setup does not open") }

        // Walk, run, stop, while another finger looks around and a third strikes.
        let o = CGPoint(x: 180, y: 300), walk = down(o)
        move(walk, .init(x: 180, y: 250)); expect("walk", ["k87+"])
        move(walk, .init(x: 180, y: 215)); expect("run", ["k16+"])
        let look = down(.init(x: 560, y: 200)); move(look, .init(x: 570, y: 195)); expect("look", ["look 22 -11"])
        let hit = down(at(.attack)); move(hit, .init(x: at(.attack).x + 10, y: at(.attack).y)); expect("strike and aim", ["m0+", "look 22 0"])
        up(hit); up(look); wait(); expect("strike ends", ["m0-"])
        up(walk); wait(); events.sort(); expect("stop", ["k16-", "k87-"])

        // The game opens the bag by itself while a finger walks: nothing may stay pressed.
        let w2 = down(o); move(w2, .init(x: 180, y: 250)); events = []
        context = 3; wait(); expect("another screen releases keys", ["k87-"])
        move(w2, .init(x: 190, y: 250)); expect("the old finger does nothing in the bag", []); up(w2)

        screen(3)
        tap(.init(x: 478, y: 220)); expect("bag: tap", ["p 0.50 0.50", "m0+", "m0-"])
        let d = down(.init(x: 400, y: 220)); move(d, .init(x: 478, y: 220)); up(d); wait(); expect("bag: drag only looks", ["p 0.42 0.50", "p 0.50 0.50"])
        tap(at(.combine)); expect("bag: combine", ["m1+", "m1-"])

        context = 5; wait(); expect("book: the pointer starts in the middle", ["p 0.50 0.50"])
        tap(.init(x: 300, y: 110)); expect("book: first tap points", ["p 0.31 0.25"])
        let b = down(.init(x: 600, y: 300)); move(b, .init(x: 600, y: 320)); up(b); wait(); expect("book: slow push", ["p 0.31 0.28"])
        tap(.init(x: 302, y: 124)); expect("book: tap on the pointer chooses", ["m0+", "m0-"])
        tap(at(.choose)); expect("book: choose", ["m0+", "m0-"])
        tap(at(.close)); expect("book: back", ["k27+", "k27-"])

        screen(1)
        tap(.init(x: 478, y: 220)); expect("menu: tap", ["p 0.50 0.50", "m0+", "m0-"])
        let s = down(.init(x: 300, y: 220)); move(s, .init(x: 320, y: 220)); wait(); move(s, .init(x: 478, y: 220)); up(s); wait()
        expect("menu: slider", ["p 0.31 0.50", "p 0.31 0.50", "p 0.33 0.50", "m0+", "p 0.50 0.50", "m0-"])
        let f1 = down(.init(x: 300, y: 200)), f2 = down(.init(x: 400, y: 200)); events = []
        move(f1, .init(x: 300, y: 224)); move(f2, .init(x: 400, y: 224)); up(f1); up(f2); wait(); expect("menu: two fingers scroll", ["wheel 1"])

        // SDL puts its Metal view into the window after the overlay, above it. Fingers must still reach the overlay.
        let window = UIView(frame: c.bounds), metal = UIView(frame: c.bounds)
        window.addSubview(c); window.addSubview(metal); wait()
        if window.hitTest(.init(x: 478, y: 220), with: nil) !== c { failed += 1; print("FAIL the game's view above the overlay takes the touches") }

        // Without word from the host the controls follow their own buttons.
        context = 2; wait(); context = -1; wait(); events = []
        tap(at(.bag)); if c.mode != .inventory { failed += 1; print("FAIL fallback: bag") }
        tap(at(.close)); if c.mode != .world { failed += 1; print("FAIL fallback: back") }
        print(failed == 0 ? "touches: all checks passed" : "touches: \(failed) failed")
        UserDefaults.standard.removeObject(forKey: ControlSettings.key)
        exit(failed == 0 ? 0 : 1)
    }
}
