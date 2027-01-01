import SwiftUI

@main
struct LauncherApp: App {
    @State private var model = LauncherModel()
    @Environment(\.scenePhase) private var phase

    var body: some Scene {
        WindowGroup {
            LauncherView(model: model)
                .preferredColorScheme(.dark)
                .task {
                    #if DEBUG && targetEnvironment(macCatalyst)
                    if let folder = ProcessInfo.processInfo.environment["FOREST_SHOTS"] { await Shots.take(into: folder) }
                    #endif
                    #if targetEnvironment(simulator)
                    // Tests: FOREST_TEST_PLAY=<game folder> starts the port without Steam. Not in the iPhone's app.
                    if let game = ProcessInfo.processInfo.environment["FOREST_TEST_PLAY"] {
                        _ = GameEntry.start(game: URL(filePath: game), saves: GameFolders.saves)
                        return
                    }
                    #endif
                    await model.start()
                }
        }
        .onChange(of: phase) { _, now in model.sceneChanged(active: now == .active) }
    }
}
