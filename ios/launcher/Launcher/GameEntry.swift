// Where the port plugs in.
//
// The port links a C function into this app:
//
//     int forest_ios_run(const char *game_folder, const char *save_folder);
//
// It is called on the main thread with the launcher still on screen, returns at once and starts the game on the next turn of
// the run loop (src/host/ios_app.mm). 2: TheForest32.exe is not in game_folder.
// game_folder is what forest-host takes from FOREST_GAME. Until the function is linked, the launcher says so.
import Foundation

enum GameEntry {
    private typealias Run = @convention(c) (UnsafePointer<CChar>, UnsafePointer<CChar>) -> Int32
    private static let run: Run? = dlsym(UnsafeMutableRawPointer(bitPattern: -2), "forest_ios_run").map { unsafeBitCast($0, to: Run.self) }

    static var isLinked: Bool { run != nil }

    @MainActor static func start(game: URL, saves: URL) -> Int32? {
        try? FileManager.default.createDirectory(at: saves, withIntermediateDirectories: true)
        return run.map { f in game.path.withCString { g in saves.path.withCString { f(g, $0) } } }
    }
}

/// The port's log of the last start and of the one before it (Documents, also in the Files app).
enum GameLog {
    static var files: [URL] {
        ["forest.log", "forest-previous.log"].map { URL.documentsDirectory.appending(path: $0) }.filter { FileManager.default.fileExists(atPath: $0.path) }
    }
    /// Why the last start ended, when the port could still write it.
    static var failure: String? {
        guard let url = files.first, let f = try? FileHandle(forReadingFrom: url), let end = try? f.seekToEnd() else { return nil }
        try? f.seek(toOffset: end > 65536 ? end - 65536 : 0)
        let text = String(decoding: (try? f.readToEnd()) ?? Data(), as: UTF8.self)
        return text.split(separator: "\n").last { $0.contains("FATAL:") || $0.hasPrefix("crash:") }.map { String($0.prefix(160)) }
    }
}

enum GameFolders {
    static let base = URL.applicationSupportDirectory.appending(path: "TheForest")
    static let game = base.appending(path: "game"), state = base.appending(path: "download"), saves = base.appending(path: "saves")
    static let installed = state.appending(path: "installed.json")

    static func prepare() throws {
        try FileManager.default.createDirectory(at: state, withIntermediateDirectories: true)
        try FileManager.default.createDirectory(at: game, withIntermediateDirectories: true)
        // 6 GB that Steam can give again do not belong in the iCloud backup.
        for var url in [game, state] { var v = URLResourceValues(); v.isExcludedFromBackup = true; try url.setResourceValues(v) }
    }
}
