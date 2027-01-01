// Pictures of the launcher's screens without a Simulator: a Mac Catalyst build run with FOREST_SHOTS=<folder> (tests/shots.sh).
#if DEBUG && targetEnvironment(macCatalyst)
import SwiftUI

@MainActor enum Shots {
    static func take(into folder: String) async {
        guard let scene = UIApplication.shared.connectedScenes.first as? UIWindowScene else { exit(2) }
        // iPhone 16 Pro Max: points and safe areas, upright and on its side
        let upright = (CGSize(width: 440, height: 956), UIEdgeInsets(top: 62, left: 0, bottom: 34, right: 0))
        let side = (CGSize(width: 956, height: 440), UIEdgeInsets(top: 0, left: 62, bottom: 21, right: 62))
        for name in ["signedout", "password", "confirm", "approve", "ready", "download", "paused", "installed", "settings", "settings-custom"] {
            let model = LauncherModel()
            if name == "approve" { model.signInWithCode() } else { setenv("FOREST_DEMO", name, 1); await model.start() }
            if name == "approve" { try? await Task.sleep(for: .seconds(6)) }
            let settings = GameSettings(store: UserDefaults(suiteName: "shots")!)
            settings.choose(.balanced)
            if name == "settings-custom" { settings[.lines] = 900; settings[.shadows] = 2 }
            // "-all": the whole list of settings at once
            let sizes = [("", upright), ("-side", side)] + (name == "settings" ? [("-all", (CGSize(width: 440, height: 1180), upright.1))] : [])
            for (suffix, (size, insets)) in sizes {
                let view = name.hasPrefix("settings") ? AnyView(SettingsView(settings: settings)) : AnyView(LauncherView(model: model))
                let host = UIHostingController(rootView: view.preferredColorScheme(.dark))
                let window = UIWindow(windowScene: scene)
                window.overrideUserInterfaceStyle = .dark
                window.frame = CGRect(origin: .zero, size: size)
                window.rootViewController = host
                window.isHidden = false
                host.view.frame = window.bounds
                window.layoutIfNeeded()
                let bar = window.safeAreaInsets.top // the Mac window's title bar
                host.additionalSafeAreaInsets = UIEdgeInsets(top: insets.top - bar, left: insets.left, bottom: insets.bottom, right: insets.right)
                try? await Task.sleep(for: .seconds(1))
                let format = UIGraphicsImageRendererFormat(); format.scale = 2
                let image = UIGraphicsImageRenderer(size: size, format: format).image { _ in
                    _ = host.view.drawHierarchy(in: CGRect(origin: .zero, size: size), afterScreenUpdates: true)
                }
                try? image.pngData()?.write(to: URL(filePath: folder).appending(path: name + suffix + ".png"))
                window.isHidden = true
            }
            if name == "approve" { model.cancelSignIn() }
        }
        exit(0)
    }
}
#endif
