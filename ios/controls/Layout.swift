// What is on the screen, where, and which key of the game it presses. No UIKit here: tests/run.sh checks it on the Mac.
// The keys are the game's default keyboard map (Rewired data in the player's own copy); a changed map in the game's options
// is not followed.
import CoreGraphics
import Foundation

/// TheForest.Utils.InputState, see ForestTouch.h.
enum GameContext: Int { case unknown = -1, locked, menu, world, inventory, chat, book, radial, saving }

enum Mode: String, CaseIterable, Codable {
    case world, inventory, book, menu
    init?(_ c: GameContext) {
        switch c {
        case .unknown: return nil
        case .world, .locked, .saving: self = .world
        case .inventory: self = .inventory
        case .book: self = .book
        case .menu, .chat, .radial: self = .menu
        }
    }
}

enum Binding: Hashable {
    case key(Int, Int)  // virtual key, scan code
    case mouse(Int)
    static let forward = Binding.key(0x57, 0x11), left = Binding.key(0x41, 0x1e), back = Binding.key(0x53, 0x1f), right = Binding.key(0x44, 0x20)
    static let run = Binding.key(0x10, 0x2a), escape = Binding.key(0x1b, 0x01), ctrl = Binding.key(0x11, 0x1d)
}

enum ControlID: String, CaseIterable, Codable {
    case attack, block, jump, crouch, take, craft, rotate, drop, lighter
    case slot1, slot2, slot3, slot4
    case bag, book, pause, more
    case rest, map, utility, walkie, settings
    case equip, combine, batch, choose, close, pointer
}

struct ControlSpec {
    enum Corner { case topLeft, topRight, bottomRight }
    enum Kind { case hold, latch, action }  // latch: stays pressed until the next tap
    let id: ControlID
    let modes: Set<Mode>
    let corner: Corner
    let inset: CGPoint  // from the corner of the safe area to the centre
    let radius: CGFloat
    let binding: Binding?
    var kind = Kind.hold
    var inTray = false  // shown when "more" is open
    let ru: String, en: String
}

/// The game's round gauge of health, energy and hunger, measured on a 1568 x 720 picture: centre from the bottom right corner and
/// radius, in parts of the picture's height. The attack group stands around it.
let gauge = (right: CGFloat(0.171), bottom: CGFloat(0.143), radius: CGFloat(0.081))

let controlSpecs: [ControlSpec] = [
    .init(id: .attack, modes: [.world], corner: .bottomRight, inset: .init(x: 98, y: 116), radius: 38, binding: .mouse(0), ru: "Удар", en: "Attack"),
    .init(id: .block, modes: [.world], corner: .bottomRight, inset: .init(x: 178, y: 74), radius: 30, binding: .mouse(1), ru: "Блок", en: "Block"),
    .init(id: .jump, modes: [.world], corner: .bottomRight, inset: .init(x: 98, y: 31), radius: 29, binding: .key(0x20, 0x39), ru: "Прыжок", en: "Jump"),
    .init(id: .crouch, modes: [.world], corner: .bottomRight, inset: .init(x: 240, y: 34), radius: 25, binding: .ctrl, kind: .latch, ru: "Присесть", en: "Crouch"),
    .init(id: .take, modes: [.world], corner: .bottomRight, inset: .init(x: 184, y: 154), radius: 30, binding: .key(0x45, 0x12), ru: "Взять · E", en: "Take · E"),
    .init(id: .craft, modes: [.world], corner: .bottomRight, inset: .init(x: 108, y: 200), radius: 24, binding: .key(0x43, 0x2e), ru: "Действие · C", en: "Use · C"),
    .init(id: .rotate, modes: [.world], corner: .bottomRight, inset: .init(x: 252, y: 108), radius: 24, binding: .key(0x52, 0x13), ru: "Повернуть · R", en: "Rotate · R"),
    .init(id: .drop, modes: [.world, .inventory], corner: .bottomRight, inset: .init(x: 250, y: 174), radius: 22, binding: .key(0x47, 0x22), ru: "Бросить · G", en: "Drop · G"),
    .init(id: .lighter, modes: [.world], corner: .bottomRight, inset: .init(x: 30, y: 168), radius: 22, binding: .key(0x4c, 0x26), ru: "Огонь · L", en: "Light · L"),
    .init(id: .slot1, modes: [.world], corner: .topLeft, inset: .init(x: 24, y: 32), radius: 20, binding: .key(0x31, 0x02), ru: "1", en: "1"),
    .init(id: .slot2, modes: [.world], corner: .topLeft, inset: .init(x: 74, y: 32), radius: 20, binding: .key(0x32, 0x03), ru: "2", en: "2"),
    .init(id: .slot3, modes: [.world], corner: .topLeft, inset: .init(x: 124, y: 32), radius: 20, binding: .key(0x33, 0x04), ru: "3", en: "3"),
    .init(id: .slot4, modes: [.world], corner: .topLeft, inset: .init(x: 174, y: 32), radius: 20, binding: .key(0x34, 0x05), ru: "4", en: "4"),
    .init(id: .pause, modes: [.world], corner: .topRight, inset: .init(x: 23, y: 32), radius: 21, binding: .escape, ru: "Меню", en: "Menu"),
    .init(id: .bag, modes: [.world], corner: .topRight, inset: .init(x: 81, y: 32), radius: 24, binding: .key(0x49, 0x17), ru: "Рюкзак", en: "Bag"),
    .init(id: .book, modes: [.world], corner: .topRight, inset: .init(x: 142, y: 32), radius: 24, binding: .key(0x42, 0x30), ru: "Книга", en: "Book"),
    .init(id: .more, modes: [.world], corner: .topRight, inset: .init(x: 200, y: 32), radius: 21, binding: nil, kind: .action, ru: "Ещё", en: "More"),
    .init(id: .settings, modes: [.world], corner: .topRight, inset: .init(x: 23, y: 100), radius: 21, binding: nil, kind: .action, inTray: true, ru: "Настройка", en: "Setup"),
    .init(id: .walkie, modes: [.world], corner: .topRight, inset: .init(x: 81, y: 100), radius: 22, binding: .key(0x51, 0x10), inTray: true, ru: "Рация · Q", en: "Radio · Q"),
    .init(id: .utility, modes: [.world], corner: .topRight, inset: .init(x: 142, y: 100), radius: 22, binding: .key(0x50, 0x19), inTray: true, ru: "Прибор · P", en: "Tool · P"),
    .init(id: .map, modes: [.world], corner: .topRight, inset: .init(x: 203, y: 100), radius: 22, binding: .key(0x4d, 0x32), inTray: true, ru: "Карта · M", en: "Map · M"),
    .init(id: .rest, modes: [.world], corner: .topRight, inset: .init(x: 264, y: 100), radius: 22, binding: .key(0x5a, 0x2c), inTray: true, ru: "Спать · Z", en: "Sleep · Z"),
    .init(id: .close, modes: [.inventory, .book, .menu], corner: .topRight, inset: .init(x: 25, y: 34), radius: 24, binding: .escape, ru: "Назад", en: "Back"),
    .init(id: .equip, modes: [.inventory], corner: .bottomRight, inset: .init(x: 104, y: 134), radius: 32, binding: .mouse(0), ru: "Взять", en: "Equip"),
    .init(id: .combine, modes: [.inventory], corner: .bottomRight, inset: .init(x: 104, y: 44), radius: 32, binding: .mouse(1), ru: "В крафт", en: "Combine"),
    .init(id: .batch, modes: [.inventory], corner: .bottomRight, inset: .init(x: 182, y: 36), radius: 24, binding: .ctrl, kind: .latch, ru: "Пачкой", en: "Batch"),
    .init(id: .choose, modes: [.book], corner: .bottomRight, inset: .init(x: 98, y: 116), radius: 38, binding: .mouse(0), ru: "Выбрать", en: "Choose"),
    .init(id: .pointer, modes: Set(Mode.allCases), corner: .topLeft, inset: .init(x: 238, y: 32), radius: 20, binding: nil, kind: .action, ru: "Режим", en: "Mode"),
]
let specByID = Dictionary(uniqueKeysWithValues: controlSpecs.map { ($0.id, $0) })

/// Everything the player can change; kept in UserDefaults as JSON.
struct ControlSettings: Codable, Equatable {
    struct Override: Codable, Equatable { var dx: CGFloat = 0, dy: CGFloat = 0, scale: CGFloat = 1, hidden = false }
    var sensitivity: CGFloat = 1
    var invertY = false
    var size: CGFloat = 1
    var opacity: CGFloat = 0.75
    var labels = true
    var haptics = true
    var leftHanded = false
    var crouchToggleInGame = false  // the game's own "crouch toggle" option is on: send taps instead of a held key
    var overrides: [String: Override] = [:]

    static let key = "forest.controls.v1"
    static func load(_ d: UserDefaults = .standard) -> ControlSettings {
        d.data(forKey: key).flatMap { try? JSONDecoder().decode(ControlSettings.self, from: $0) } ?? .init()
    }
    func save(_ d: UserDefaults = .standard) { d.set(try? JSONEncoder().encode(self), forKey: Self.key) }
}

/// Never deleted or hidden: without them the player could not leave a screen or get back here.
let unhideable: Set<ControlID> = [.pause, .close, .more, .settings]

struct Placed { let spec: ControlSpec; let center: CGPoint; let radius: CGFloat }

/// Safe is the part of the screen without the Dynamic Island and the home indicator.
func place(_ s: ControlSpec, in safe: CGRect, _ set: ControlSettings) -> Placed {
    let o = set.overrides[s.id.rawValue] ?? .init()
    let r = s.radius * set.size * o.scale
    // Bigger buttons move apart with their size, so the default groups do not overlap.
    let i = CGPoint(x: s.inset.x * max(1, set.size), y: s.inset.y * max(1, set.size))
    var p: CGPoint
    switch s.corner {
    case .topLeft: p = .init(x: safe.minX + i.x, y: safe.minY + i.y)
    case .topRight: p = .init(x: safe.maxX - i.x, y: safe.minY + i.y)
    case .bottomRight: p = .init(x: safe.maxX - i.x, y: safe.maxY - i.y)
    }
    if set.leftHanded { p.x = safe.minX + safe.maxX - p.x }
    p.x = min(max(p.x + o.dx, safe.minX + r), safe.maxX - r)
    p.y = min(max(p.y + o.dy, safe.minY + r), safe.maxY - r)
    return .init(spec: s, center: p, radius: r)
}

/// The control under a finger: the nearest one, with a margin around it for thumbs.
func hit(_ p: CGPoint, _ all: [Placed]) -> ControlID? {
    all.map { ($0, hypot($0.center.x - p.x, $0.center.y - p.y) - $0.radius) }.filter { $0.1 < 8 }.min { $0.1 < $1.1 }?.0.spec.id
}

/// Stick offset (in radii, y down) -> held keys. Past the rim: run.
func stickKeys(_ v: CGPoint) -> Set<Binding> {
    let n = hypot(v.x, v.y)
    guard n > 0.22 else { return [] }
    var k = Set<Binding>()
    if v.y / n < -0.38 { k.insert(.forward) }
    if v.y / n > 0.38 { k.insert(.back) }
    if v.x / n < -0.38 { k.insert(.left) }
    if v.x / n > 0.38 { k.insert(.right) }
    if n > 1.15 { k.insert(.run) }
    return k
}

/// Presses and releases, spaced so that the game sees each of them: at 20 frames a second a quick tap would otherwise begin
/// and end inside one frame.
final class Outbox {
    static let hold = 0.1, gap = 0.06
    var emit: (Binding, Bool) -> Void = { _, _ in }
    var now: () -> Double = { ProcessInfo.processInfo.systemUptime }
    var later: (Double, @escaping () -> Void) -> Void = { t, f in
        // A timer, not the main queue: that one stands still if the game's endless loop was started from one of its blocks.
        RunLoop.main.add(Timer(timeInterval: t, repeats: false) { _ in f() }, forMode: .common)
    }
    private var free: [Binding: Double] = [:]
    private(set) var down = Set<Binding>()

    func set(_ b: Binding, _ d: Bool, delay: Double = 0) {
        guard down.contains(b) != d else { return }
        if d { down.insert(b) } else { down.remove(b) }
        let t0 = now(), t = max(t0 + delay, free[b] ?? 0)
        free[b] = t + (d ? Self.hold : Self.gap)
        if t <= t0 { emit(b, d) } else { later(t - t0) { [weak self] in self?.emit(b, d) } }
    }
    func tap(_ b: Binding, delay: Double = 0) { set(b, false); set(b, true, delay: delay); set(b, false) }
    func releaseAll() { for b in down { set(b, false) } }
}
