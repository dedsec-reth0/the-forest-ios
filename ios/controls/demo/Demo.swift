// A stand-in for the game to try the controls on: a forest of cones made here in code (nothing from the game). It gets
// exactly what the port would get, through the functions of ForestTouch.h, and shows it at the bottom.
import SceneKit
import UIKit

final class World {
    static let shared = World()
    var down = Set<Int32>(), yaw: Float = 0, pitch: Float = 0, pointer = CGPoint.zero, context: Int32 = 2
    var log: [String] = [], changed: () -> Void = {}
    func add(_ s: String) {
        if s.hasPrefix("look"), log.last?.hasPrefix("look") == true { log.removeLast() }
        if s.hasPrefix("pointer"), log.last?.hasPrefix("pointer") == true { log.removeLast() }
        log.append(s); if log.count > 7 { log.removeFirst() }
        NSLog("touch: %@", s)
        changed()
    }
}
private let names: [Int32: String] = [0x10: "Shift", 0x11: "Ctrl", 0x1b: "Esc", 0x20: "Space"]
@_cdecl("forest_touch_key") public func dKey(_ vk: Int32, _ scan: Int32, _ d: Int32) {
    let w = World.shared
    if d != 0 { w.down.insert(vk) } else { w.down.remove(vk) }
    w.add((names[vk] ?? String(UnicodeScalar(UInt8(vk)))) + (d != 0 ? "↓" : "↑"))
    guard d == 0, w.context >= 0 else { return }  // the game's own screens
    switch (vk, w.context) {
    case (0x49, 2): w.context = 3
    case (0x42, 2): w.context = 5
    case (0x1b, 2): w.context = 1
    case (0x1b, _), (0x49, 3), (0x42, 5): w.context = 2
    default: break
    }
}
@_cdecl("forest_touch_button") public func dButton(_ b: Int32, _ d: Int32) { World.shared.add((b == 0 ? "LMB" : "RMB") + (d != 0 ? "↓" : "↑")) }
@_cdecl("forest_touch_look") public func dLook(_ x: Int32, _ y: Int32) {
    let w = World.shared
    w.yaw -= Float(x) * 0.0022; w.pitch = min(max(w.pitch - Float(y) * 0.0022, -1.3), 1.3)
    w.add("look \(x),\(y)")
}
@_cdecl("forest_touch_pointer") public func dPointer(_ x: Double, _ y: Double) { World.shared.pointer = .init(x: x, y: y); World.shared.add(String(format: "pointer %.3f %.3f", x, y)) }
@_cdecl("forest_touch_wheel") public func dWheel(_ n: Int32) { World.shared.add("wheel \(n)") }
@_cdecl("forest_touch_tools") public func dTools(_ ask: Int32) -> Int32 { ask != 0 ? -1 : 2 }  // a pedometer and nothing else
@_cdecl("forest_touch_context") public func dContext() -> Int32 { World.shared.context }

final class DemoController: UIViewController, SCNSceneRendererDelegate {
    private let ring = CAShapeLayer(), scn = SCNView(), eye = SCNNode(), line = UILabel(), screen = UILabel()
    override var prefersStatusBarHidden: Bool { true }
    override var prefersHomeIndicatorAutoHidden: Bool { true }
    override var preferredScreenEdgesDeferringSystemGestures: UIRectEdge { .all }
    override var supportedInterfaceOrientations: UIInterfaceOrientationMask { .landscape }
    override func viewDidLoad() {
        super.viewDidLoad()
        let s = SCNScene()
        s.background.contents = UIColor(red: 0.60, green: 0.70, blue: 0.72, alpha: 1)
        s.fogColor = UIColor(red: 0.60, green: 0.70, blue: 0.72, alpha: 1); s.fogStartDistance = 12; s.fogEndDistance = 60
        let floor = SCNFloor(); floor.reflectivity = 0; floor.firstMaterial?.diffuse.contents = UIColor(red: 0.27, green: 0.31, blue: 0.17, alpha: 1)
        s.rootNode.addChildNode(SCNNode(geometry: floor))
        let leaf = SCNMaterial(), bark = SCNMaterial()
        leaf.diffuse.contents = UIColor(red: 0.13, green: 0.27, blue: 0.16, alpha: 1); bark.diffuse.contents = UIColor(red: 0.30, green: 0.22, blue: 0.16, alpha: 1)
        var g = SystemRandomNumberGenerator2(state: 7)
        for _ in 0..<170 {
            let x = Float.random(in: -45...45, using: &g), z = Float.random(in: -45...45, using: &g), h = CGFloat.random(in: 5...11, using: &g)
            if hypot(x, z) < 4 { continue }
            let tree = SCNNode(); tree.position = .init(x, 0, z)
            let trunk = SCNCylinder(radius: 0.18, height: h * 0.5); trunk.materials = [bark]
            let t = SCNNode(geometry: trunk); t.position.y = Float(h * 0.25); tree.addChildNode(t)
            for i in 0..<3 {
                let c = SCNCone(topRadius: 0, bottomRadius: 1.7 - CGFloat(i) * 0.4, height: h * 0.42); c.radialSegmentCount = 9; c.materials = [leaf]
                let n = SCNNode(geometry: c); n.position.y = Float(h * (0.42 + 0.22 * Double(i))); tree.addChildNode(n)
            }
            s.rootNode.addChildNode(tree)
        }
        let sun = SCNNode(); sun.light = SCNLight(); sun.light!.type = .directional; sun.eulerAngles = .init(-0.9, 0.6, 0); s.rootNode.addChildNode(sun)
        let sky = SCNNode(); sky.light = SCNLight(); sky.light!.type = .ambient; sky.light!.intensity = 450; s.rootNode.addChildNode(sky)
        eye.camera = SCNCamera(); eye.camera!.fieldOfView = 60; eye.position = .init(0, 1.7, 0); s.rootNode.addChildNode(eye)
        scn.scene = s; scn.pointOfView = eye; scn.delegate = self; scn.isPlaying = true; scn.preferredFramesPerSecond = 60
        scn.frame = view.bounds; scn.autoresizingMask = [.flexibleWidth, .flexibleHeight]; view.addSubview(scn)
        for l in [line, screen] { l.textColor = .white; l.textAlignment = .center; l.layer.shadowOpacity = 1; l.layer.shadowRadius = 2; l.layer.shadowOffset = .zero; view.addSubview(l) }
        line.font = .monospacedSystemFont(ofSize: 11, weight: .medium); screen.font = .systemFont(ofSize: 15, weight: .semibold)
        ring.fillColor = UIColor.black.withAlphaComponent(0.3).cgColor; ring.strokeColor = UIColor.white.withAlphaComponent(0.6).cgColor; ring.lineWidth = 4
        view.layer.addSublayer(ring)  // where the game draws its gauge
        World.shared.changed = { [weak self] in self?.show() }
    }
    private func show() {
        let w = World.shared
        line.text = w.log.joined(separator: "  ")
        let title = [1: "меню игры", 3: "инвентарь", 5: "книга"][Int(w.context)] ?? ""
        screen.text = title.isEmpty ? "" : "Здесь будет \(title). Стенд для проверки касаний"
        ring.isHidden = !title.isEmpty
        scn.alpha = title.isEmpty ? 1 : 0.35
    }
    override func viewDidLayoutSubviews() {
        super.viewDidLayoutSubviews()
        let h = view.bounds.height, r = gauge.radius * h
        ring.path = CGPath(ellipseIn: .init(x: view.bounds.width - gauge.right * h - r, y: h - gauge.bottom * h - r, width: 2 * r, height: 2 * r), transform: nil)
        line.frame = .init(x: 250, y: view.bounds.height - 24, width: view.bounds.width - 540, height: 16)
        screen.frame = .init(x: 0, y: view.bounds.midY - 12, width: view.bounds.width, height: 24)
    }
    private var last = 0.0
    func renderer(_ r: SCNSceneRenderer, updateAtTime t: TimeInterval) {
        let dt = Float(min(t - last, 0.1)); last = t
        DispatchQueue.main.async { [self] in
            let w = World.shared, d = w.down
            let f = Float(d.contains(0x57) ? 1 : 0) - Float(d.contains(0x53) ? 1 : 0), s = Float(d.contains(0x44) ? 1 : 0) - Float(d.contains(0x41) ? 1 : 0)
            let v = (d.contains(0x10) ? 7 : 3.2) * dt
            eye.position.x += (-sin(w.yaw) * f + cos(w.yaw) * s) * v
            eye.position.z += (-cos(w.yaw) * f - sin(w.yaw) * s) * v
            eye.position.y += ((d.contains(0x11) ? 0.9 : 1.7) - eye.position.y) * 0.2
            eye.eulerAngles = .init(w.pitch, w.yaw, 0)
        }
    }
}
struct SystemRandomNumberGenerator2: RandomNumberGenerator {
    var state: UInt64
    mutating func next() -> UInt64 { state = state &* 6364136223846793005 &+ 1442695040888963407; return state ^ (state >> 31) }
}

@main final class AppDelegate: UIResponder, UIApplicationDelegate {
    func application(_ a: UIApplication, configurationForConnecting s: UISceneSession, options: UIScene.ConnectionOptions) -> UISceneConfiguration {
        let c = UISceneConfiguration(name: nil, sessionRole: s.role); c.delegateClass = SceneDelegate.self; return c
    }
}
final class SceneDelegate: UIResponder, UIWindowSceneDelegate {
    var window: UIWindow?
    func scene(_ scene: UIScene, willConnectTo session: UISceneSession, options: UIScene.ConnectionOptions) {
        guard let ws = scene as? UIWindowScene else { return }
        let w = UIWindow(windowScene: ws); w.rootViewController = DemoController(); w.makeKeyAndVisible(); window = w
        forestControlsAttach(Unmanaged.passUnretained(w).toOpaque())
        DispatchQueue.main.asyncAfter(deadline: .now() + 1) { NSLog("touch: screen %@ safe %@", "\(w.bounds)", "\(w.safeAreaInsets)") }
    }
}
