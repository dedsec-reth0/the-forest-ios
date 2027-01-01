// The touch controls over the game's picture. Nothing here redraws by itself: layers change only when a finger does
// something, so the overlay costs the phone no frames and no heat.
import UIKit

final class ControlButton: UIView {
    let id: ControlID
    private let stone = CAShapeLayer(), icon = CAShapeLayer(), caption = UILabel(), numeral = UILabel()
    var lit = false { didSet { if lit != oldValue { paint() } } }

    init(_ id: ControlID) {
        self.id = id
        super.init(frame: .zero)
        isUserInteractionEnabled = false
        stone.lineWidth = 1.25
        icon.fillColor = nil; icon.lineWidth = 1.7; icon.lineCap = .round; icon.lineJoin = .round
        layer.addSublayer(stone); layer.addSublayer(icon)
        for l in [caption, numeral] {
            l.textColor = Ink.bone; l.textAlignment = .center
            l.layer.shadowOpacity = 0.9; l.layer.shadowRadius = 1.5; l.layer.shadowOffset = .zero
            addSubview(l)
        }
        isAccessibilityElement = true
        accessibilityTraits = .button
        accessibilityLabel = specByID[id].map { t($0.ru, $0.en) }
        paint()
    }
    required init?(coder: NSCoder) { fatalError() }

    func layout(_ p: Placed, labels: Bool) {
        let r = p.radius
        bounds = .init(x: 0, y: 0, width: 2 * r, height: 2 * r)
        center = p.center
        CATransaction.begin(); CATransaction.setDisableActions(true)
        stone.path = Icons.pebble(id, radius: r)
        icon.path = Icons.path(id, center: .init(x: r, y: r), size: r * 1.05)
        icon.lineWidth = max(1.5, r * 0.065)
        CATransaction.commit()
        let isSlot = Icons.strokes[id] == nil
        numeral.isHidden = !isSlot
        numeral.text = t(p.spec.ru, p.spec.en)
        numeral.font = .monospacedDigitSystemFont(ofSize: r * 0.95, weight: .medium)
        numeral.frame = bounds
        caption.isHidden = isSlot || !labels
        caption.text = t(p.spec.ru, p.spec.en)
        caption.font = .systemFont(ofSize: 10, weight: .semibold)
        caption.sizeToFit()
        caption.center = .init(x: r, y: 2 * r + 6)
    }

    private func paint() {
        CATransaction.begin(); CATransaction.setDisableActions(true)
        stone.fillColor = (lit ? Ink.ember.withAlphaComponent(0.85) : Ink.coal.withAlphaComponent(0.62)).cgColor
        stone.strokeColor = Ink.bone.withAlphaComponent(lit ? 1 : 0.55).cgColor
        icon.strokeColor = (lit ? Ink.coal : Ink.bone).cgColor
        numeral.textColor = lit ? Ink.coal : Ink.bone
        CATransaction.commit()
    }
}

final class StickView: UIView {
    static let radius: CGFloat = 60
    private let rim = CAShapeLayer(), knob = CAShapeLayer(), arrow = CAShapeLayer()
    override init(frame: CGRect) {
        let r = Self.radius
        super.init(frame: .init(x: 0, y: 0, width: 2 * r, height: 2 * r))
        isUserInteractionEnabled = false
        rim.path = CGPath(ellipseIn: bounds, transform: nil); rim.fillColor = Ink.coal.withAlphaComponent(0.28).cgColor
        rim.strokeColor = Ink.bone.withAlphaComponent(0.45).cgColor; rim.lineWidth = 1.25
        knob.path = CGPath(ellipseIn: .init(x: 0, y: 0, width: 50, height: 50), transform: nil); knob.bounds = .init(x: 0, y: 0, width: 50, height: 50)
        knob.lineWidth = 1.25
        let a = CGMutablePath()  // above the rim: run
        a.move(to: .init(x: r - 7, y: -9)); a.addLine(to: .init(x: r, y: -16)); a.addLine(to: .init(x: r + 7, y: -9))
        arrow.path = a; arrow.fillColor = nil; arrow.lineWidth = 2; arrow.lineCap = .round; arrow.lineJoin = .round
        for l in [rim, arrow, knob] { layer.addSublayer(l) }
        isAccessibilityElement = true
        accessibilityLabel = t("Движение", "Move")
        move(.zero)
    }
    required init?(coder: NSCoder) { fatalError() }
    func move(_ v: CGPoint) {  // in radii
        let n = max(1, hypot(v.x, v.y)), r = Self.radius, run = hypot(v.x, v.y) > 1.15
        CATransaction.begin(); CATransaction.setDisableActions(true)
        knob.position = .init(x: r + v.x / n * r, y: r + v.y / n * r)
        knob.fillColor = (run ? Ink.ember : Ink.bone).withAlphaComponent(v == .zero ? 0.35 : 0.8).cgColor
        arrow.strokeColor = (run ? Ink.ember : Ink.bone.withAlphaComponent(0.45)).cgColor
        CATransaction.commit()
    }
}

final class TouchControls: UIView {
    var settings = ControlSettings.load() { didSet { if settings != oldValue { settings.save(); setNeedsLayout() } } }
    /// The game's picture inside this view, when it does not fill the screen.
    var gameRect: CGRect?
    /// Asks the port which screen the game shows. nil in tests.
    var contextSource: () -> GameContext = { GameContext(rawValue: Int(forest_touch_context())) ?? .unknown }

    private(set) var mode = Mode.menu
    private var hostKnows = false
    private let outbox = Outbox()
    private var buttons: [ControlID: ControlButton] = [:]
    private var placed: [Placed] = []
    private let stick = StickView()
    private let cursor = CAShapeLayer()
    private var trayOpen = false { didSet { if trayOpen && !oldValue { _ = forest_touch_tools(1); tools = -1 }; setNeedsLayout() } }
    private var tools = -1
    private let hint = UILabel()
    private var hintEnd: Timer?
    /// The game ignores these keys without a word when the thing is missing: say what is.
    private func missing(_ id: ControlID) -> String? {
        guard tools >= 0 else { return nil }
        switch id {
        case .map where tools & 1 == 0: return t("Карты пока нет. Её нужно найти.", "You have no map yet. It has to be found.")
        case .utility where tools & 2 == 0: return t("Нет ни шагомера, ни компаса. Их нужно найти.", "You have no pedometer or compass yet.")
        case .walkie where tools & 4 == 0: return t("Рация нужна только в сетевой игре.", "The radio is for network games only.")
        case .rest where tools & 8 == 0: return tools & 16 != 0 ? t("Спать ещё рано. Попробуй позже.", "It is too early to sleep.")
            : t("Спать можно в укрытии. Построй его и подойди вплотную.", "You sleep in a shelter. Build one and stand at it.")
        default: return nil
        }
    }
    private func say(_ s: String) {
        hint.text = s
        let z = hint.sizeThatFits(.init(width: 600, height: 60))
        hint.frame = .init(x: safe.midX - z.width / 2 - 14, y: safe.minY + 150, width: z.width + 28, height: z.height + 14)
        hint.isHidden = false
        hintEnd?.invalidate()
        let e = Timer(timeInterval: 3, repeats: false) { [weak self] _ in self?.hint.isHidden = true }
        RunLoop.main.add(e, forMode: .common); hintEnd = e
    }
    private var poll: Timer?
    private let tick = UIImpactFeedbackGenerator(style: .light)

    // ---- what each finger does ----
    private enum Role {
        case button(ControlID), stick(CGPoint), look
        case pointer(start: CGPoint, moved: Bool)
        case scroll
    }
    private final class Finger { var role: Role; var last: CGPoint; init(_ r: Role, _ p: CGPoint) { role = r; last = p } }
    private var fingers: [UITouch: Finger] = [:]
    private var holders: [ControlID: Int] = [:]
    private var aim = CGPoint(x: -1, y: -1)  // the pointer, in this view
    private var lookRest = CGPoint.zero, scrollRest: CGFloat = 0
    private var stickKeysDown = Set<Binding>()

    override init(frame: CGRect) {
        super.init(frame: frame)
        isMultipleTouchEnabled = true
        backgroundColor = .clear
        outbox.emit = { b, d in
            switch b {
            case .key(let vk, let scan): forest_touch_key(Int32(vk), Int32(scan), d ? 1 : 0)
            case .mouse(let n): forest_touch_button(Int32(n), d ? 1 : 0)
            }
        }
        addSubview(stick)
        hint.font = .systemFont(ofSize: 15, weight: .semibold); hint.textColor = Ink.bone; hint.textAlignment = .center
        hint.backgroundColor = Ink.coal.withAlphaComponent(0.85); hint.layer.cornerRadius = 12; hint.clipsToBounds = true; hint.isHidden = true
        addSubview(hint)
        for s in controlSpecs { let b = ControlButton(s.id); buttons[s.id] = b; addSubview(b) }
        cursor.path = CGPath(ellipseIn: .init(x: -11, y: -11, width: 22, height: 22), transform: nil)
        cursor.fillColor = nil; cursor.strokeColor = Ink.ember.cgColor; cursor.lineWidth = 2; cursor.isHidden = true
        layer.addSublayer(cursor)
        NotificationCenter.default.addObserver(self, selector: #selector(letGo), name: UIApplication.willResignActiveNotification, object: nil)
        // The game changes its screen by itself as well (a cutscene, death, a loaded save).
        let p = Timer(timeInterval: 0.1, repeats: true) { [weak self] _ in self?.follow() }
        p.tolerance = 0.03
        RunLoop.main.add(p, forMode: .common)
        poll = p
    }
    required init?(coder: NSCoder) { fatalError() }
    override func removeFromSuperview() { poll?.invalidate(); letGo(); super.removeFromSuperview() }

    /// SDL puts its Metal view into the window after this overlay, and again whenever it makes a new one. Touches go to the
    /// last subview, whatever zPosition says, so the overlay has to be the last one.
    private func stayInFront() {
        guard let w = superview, w.subviews.last !== self else { return }
        w.bringSubviewToFront(self)
        note("in front of the game's view again")
    }
    private var touched = false
    private func note(_ s: String) { fputs("controls: \(s)\n", stderr) }  // the port keeps stderr in forest.log

    private func follow() {
        stayInFront()
        let m = Mode(contextSource())
        if (m != nil) != hostKnows { hostKnows = m != nil; setNeedsLayout() }
        if let m { setMode(m) }
        if trayOpen && tools < 0 { tools = Int(forest_touch_tools(0)); if tools >= 0 { setNeedsLayout() } }
    }
    func setMode(_ m: Mode) {
        guard m != mode else { return }
        letGo()
        mode = m; trayOpen = false
        cursor.isHidden = true
        if m == .book { point(.init(x: bounds.midX, y: bounds.midY)) }  // the pointer must be somewhere to push it
        setNeedsLayout()
    }
    func openTray() { trayOpen = true }

    /// Every key up. Fingers still on the glass find a new role when they move.
    @objc func letGo() {
        outbox.releaseAll()
        fingers.removeAll(); holders.removeAll(); stickKeysDown = []
        stick.move(.zero); placeStick(nil)
        buttons.values.forEach { $0.lit = false }
    }

    // ---- layout ----
    var fixedInsets: UIEdgeInsets?  // for pictures made without a phone
    var safe: CGRect { bounds.inset(by: fixedInsets ?? safeAreaInsets) }
    override func safeAreaInsetsDidChange() { super.safeAreaInsetsDidChange(); setNeedsLayout() }
    func visible(_ s: ControlSpec, editing: Bool = false) -> Bool {
        guard s.modes.contains(mode) else { return false }
        if editing { return true }
        if s.id == .pointer { return !hostKnows }
        if s.inTray && !trayOpen { return false }
        return !(settings.overrides[s.id.rawValue]?.hidden ?? false) || unhideable.contains(s.id)
    }
    override func layoutSubviews() {
        super.layoutSubviews()
        placed = controlSpecs.filter { visible($0) }.map { place($0, in: safe, settings) }
        let shown = Dictionary(uniqueKeysWithValues: placed.map { ($0.spec.id, $0) })
        for (id, b) in buttons {
            b.isHidden = shown[id] == nil
            b.alpha = settings.opacity * (missing(id) == nil ? 1 : 0.45)
            if let p = shown[id] { b.layout(p, labels: settings.labels) }
            if id == .more { b.lit = trayOpen }
        }
        stick.isHidden = mode != .world
        stick.alpha = settings.opacity
        if !fingers.values.contains(where: { if case .stick = $0.role { return true }; return false }) { placeStick(nil) }
    }
    private func placeStick(_ p: CGPoint?) {
        var c = p ?? .init(x: safe.minX + 92, y: safe.maxY - 92)
        if p == nil && settings.leftHanded { c.x = safe.minX + safe.maxX - c.x }
        stick.center = c
    }
    private func onStickSide(_ p: CGPoint) -> Bool { settings.leftHanded ? p.x > bounds.width * 0.6 : p.x < bounds.width * 0.4 }

    // ---- touches ----
    override func touchesBegan(_ touches: Set<UITouch>, with event: UIEvent?) {
        if !touched { touched = true; note("first touch, screen \(mode.rawValue)") }
        for x in touches { begin(x, x.location(in: self), adopt: false) }
    }
    override func touchesMoved(_ touches: Set<UITouch>, with event: UIEvent?) {
        for x in touches {
            let p = x.location(in: self)
            if let f = fingers[x] { move(f, p) } else { begin(x, p, adopt: true) }
        }
    }
    override func touchesEnded(_ touches: Set<UITouch>, with event: UIEvent?) { for x in touches { end(x, cancelled: false) } }
    override func touchesCancelled(_ touches: Set<UITouch>, with event: UIEvent?) { for x in touches { end(x, cancelled: true) } }

    /// adopt: the finger was down before the screen changed. It may walk or look on, but presses nothing new.
    private func begin(_ x: UITouch, _ p: CGPoint, adopt: Bool) {
        if adopt && mode != .world { return }
        if !adopt, let id = hit(p, placed) { fingers[x] = Finger(.button(id), p); press(id); return }
        if mode == .world {
            let walking = fingers.values.contains { if case .stick = $0.role { return true }; return false }
            if onStickSide(p) && !walking {
                fingers[x] = Finger(.stick(p), p); placeStick(p)
            } else { fingers[x] = Finger(.look, p) }
            return
        }
        // Pointer screens. A second finger turns both into a scroll.
        if let first = fingers.values.first(where: { if case .pointer = $0.role { return true }; return false }) {
            outbox.set(.mouse(0), false)
            first.role = .scroll; scrollRest = 0
            fingers[x] = Finger(.scroll, p)
            return
        }
        fingers[x] = Finger(.pointer(start: p, moved: false), p)
        if mode != .book { point(p) }
    }

    private func move(_ f: Finger, _ p: CGPoint) {
        let d = CGPoint(x: p.x - f.last.x, y: p.y - f.last.y)
        f.last = p
        switch f.role {
        case .button(let id):
            if id == .attack || id == .block { look(d) }  // aim while striking or drawing the bow
        case .look: look(d)
        case .stick(let o):
            let v = CGPoint(x: (p.x - o.x) / StickView.radius, y: (p.y - o.y) / StickView.radius)
            stick.move(v)
            let k = stickKeys(v)
            for b in stickKeysDown.subtracting(k) { outbox.set(b, false) }
            for b in k.subtracting(stickKeysDown) { outbox.set(b, true) }
            stickKeysDown = k
        case .pointer(let start, var moved):
            if !moved && hypot(p.x - start.x, p.y - start.y) > 10 {
                moved = true
                f.role = .pointer(start: start, moved: true)
                if mode == .menu { point(start); outbox.set(.mouse(0), true, delay: Self.settle) }  // sliders, scroll bars
            }
            guard moved else { break }
            // The book's lines are 10 points high: there the finger pushes the pointer, slower than itself, and stays off the text.
            if mode == .book { point(.init(x: aim.x + d.x * 0.6, y: aim.y + d.y * 0.6)) } else { point(p) }
        case .scroll:
            scrollRest += d.y / 2  // both fingers report the same way
            let n = Int(scrollRest / 24)
            if n != 0 { scrollRest -= CGFloat(n) * 24; forest_touch_wheel(Int32(n)) }
        }
    }
    /// The game notices what is under the pointer once a frame; the click must come after that.
    static let settle = 0.09

    private func end(_ x: UITouch, cancelled: Bool) {
        guard let f = fingers.removeValue(forKey: x) else { return }
        switch f.role {
        case .button(let id): release(id)
        case .stick:
            stickKeysDown.forEach { outbox.set($0, false) }; stickKeysDown = []
            stick.move(.zero); placeStick(nil)
        case .pointer(_, let moved):
            if moved { outbox.set(.mouse(0), false) } else if cancelled { break } else if mode == .book {
                // The first tap points, a tap close to the pointer chooses.
                if hypot(f.last.x - aim.x, f.last.y - aim.y) < 30 { outbox.tap(.mouse(0)) } else { point(f.last) }
            } else { outbox.tap(.mouse(0), delay: Self.settle) }
        case .look, .scroll: break
        }
    }

    private func look(_ d: CGPoint) {
        let k = 2.2 * settings.sensitivity
        lookRest.x += d.x * k; lookRest.y += d.y * k * (settings.invertY ? -1 : 1)
        let x = lookRest.x.rounded(.towardZero), y = lookRest.y.rounded(.towardZero)
        guard x != 0 || y != 0 else { return }
        lookRest.x -= x; lookRest.y -= y
        forest_touch_look(Int32(x), Int32(y))
    }
    private func point(_ p: CGPoint) {
        let g = gameRect ?? bounds
        guard g.width > 0, g.height > 0 else { return }
        let p = CGPoint(x: min(max(p.x, g.minX), g.maxX), y: min(max(p.y, g.minY), g.maxY))
        aim = p
        forest_touch_pointer(min(max((p.x - g.minX) / g.width, 0), 1), min(max((p.y - g.minY) / g.height, 0), 1))
        CATransaction.begin(); CATransaction.setDisableActions(true)
        cursor.isHidden = mode == .menu; cursor.position = p
        CATransaction.commit()
    }

    private func press(_ id: ControlID) {
        guard let s = specByID[id], let b = buttons[id] else { return }
        if settings.haptics { tick.impactOccurred() }
        holders[id, default: 0] += 1
        if s.inTray { note("\(id.rawValue), keys under More: \(tools)") }
        if let m = missing(id) { say(m) }
        switch s.kind {
        case .action:
            switch id {
            case .more: trayOpen.toggle()
            case .settings: trayOpen = false; showSettings()
            case .pointer: setMode(mode == .world ? .menu : .world)
            default: break
            }
        case .latch:
            guard let k = s.binding else { return }
            if id == .crouch && settings.crouchToggleInGame { outbox.tap(k); return }
            let on = !outbox.down.contains(k)
            outbox.set(k, on); b.lit = on
        case .hold:
            b.lit = true
            if let k = s.binding { outbox.set(k, true) }
        }
    }
    private func release(_ id: ControlID) {
        holders[id, default: 1] -= 1
        guard holders[id] ?? 0 <= 0, let s = specByID[id], s.kind == .hold else { return }
        buttons[id]?.lit = false
        // The game wants the sleep key held for half a second of its own time; a touch is enough here.
        if let k = s.binding { outbox.set(k, false, delay: id == .rest ? 0.9 : 0) }
        if s.inTray { trayOpen = false }
        guard !hostKnows else { return }  // the game says itself which screen it shows
        switch id {
        case .bag: setMode(.inventory)
        case .book: setMode(.book)
        case .pause: setMode(.menu)
        case .close: setMode(.world)
        default: break
        }
    }

    // ---- settings ----
    func showSettings() { letGo(); present(SettingsPanel(self)) }
    func showEditor() { letGo(); present(LayoutEditor(self)) }
    private func present(_ v: UIView) {
        v.frame = bounds; v.autoresizingMask = [.flexibleWidth, .flexibleHeight]
        addSubview(v)
    }
    func hideForEditor(_ h: Bool) { buttons.values.forEach { $0.layer.opacity = h ? 0 : Float(settings.opacity) }; stick.layer.opacity = h ? 0 : Float(settings.opacity) }
}

private var attached: TouchControls?
/// The port calls this once its window exists. On the window, not on SDL's view: SDL replaces that one with its Metal view.
@_cdecl("forest_controls_attach")
public func forestControlsAttach(_ window: UnsafeMutableRawPointer?) {
    guard let window else { return }
    let w = Unmanaged<UIWindow>.fromOpaque(window).takeUnretainedValue()
    let c = TouchControls(frame: w.bounds)
    c.autoresizingMask = [.flexibleWidth, .flexibleHeight]
    w.addSubview(c)
    attached = c
    UIApplication.shared.isIdleTimerDisabled = true
}
