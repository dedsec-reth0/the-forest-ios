// The game's files: which depots to take, the manifest, and a download that can stop and go on.
import Foundation
import CryptoKit

struct DepotManifest {
    struct Chunk { let id: Data; let checksum: UInt32; let offset: UInt64; let size: Int; let packed: Int }
    struct File { let path: String; let size: UInt64; let isFolder: Bool; let chunks: [Chunk] }
    let files: [File]

    init(_ data: Data, key: Data) throws {
        var r = ByteReader(data), payload: ProtoReader?, meta: ProtoReader?
        loop: while r.left >= 8 {
            let magic = try r.u32()
            if magic == 0x32C4_15AB { break }
            let body = try r.bytes(Int(try r.u32()))
            switch magic {
            case 0x71F6_17D0: payload = try ProtoReader(body)
            case 0x1F48_12BE: meta = try ProtoReader(body)
            case 0x1B81_B817: break
            default: throw SteamError.badData
            }
        }
        guard let payload else { throw SteamError.badData }
        let encrypted = meta?.uint(4) == 1
        files = try payload.messages(1).compactMap { m in
            guard var name = m.string(1) else { throw SteamError.badData }
            if encrypted {
                guard let raw = Data(base64Encoded: name, options: .ignoreUnknownCharacters) else { throw SteamError.badData }
                name = String(decoding: try DepotCrypto.decrypt(raw, key: key).prefix { $0 != 0 }, as: UTF8.self)
            }
            let flags = m.uint(3) ?? 0
            if m.string(7)?.isEmpty == false || flags & 512 != 0 { return nil } // links: Windows depots have none
            let size = m.uint(2) ?? 0
            let chunks = try m.messages(6).map { c -> Chunk in
                let offset = c.uint(3) ?? 0
                guard let id = c.bytes(1), id.count == 20, let n = c.uint(4),
                      n <= 64 << 20, offset <= size, n <= size - offset else { throw SteamError.badData }
                return Chunk(id: Data(id), checksum: UInt32(truncatingIfNeeded: c.uint(2) ?? 0), offset: offset, size: Int(n), packed: Int(c.uint(5) ?? 0))
            }.sorted { $0.offset < $1.offset }
            return File(path: try Self.safe(name), size: size, isFolder: flags & 64 != 0, chunks: chunks)
        }
    }

    /// A relative path that stays inside the game folder.
    static func safe(_ name: String) throws -> String {
        let parts = name.replacingOccurrences(of: "\\", with: "/").split(separator: "/", omittingEmptySubsequences: true)
        guard !parts.isEmpty, !name.hasPrefix("/"), !parts.contains(where: { $0 == ".." || $0 == "." || $0.contains("\0") || $0.contains(":") })
        else { throw SteamError.unsafePath }
        return parts.joined(separator: "/")
    }
}

struct DepotChoice: Equatable, Codable { let depot: UInt32; let manifest: UInt64; var size: Int64 = 0; var download: Int64 = 0 }

enum GameCatalog {
    static let app: UInt32 = 242760 // The Forest
    static let depot: UInt32 = 242761
    /// The build the port's recompiled code was made from. Another build of the exe would not match that code,
    /// so the launcher asks for this one even if the store gets a newer one. Change it together with tools/regen.sh.
    static let portBuild: [UInt32: UInt64] = [depot: 1816573600225453267]

    /// Files the game writes over at start. Once downloaded they are the game's own: neither damage nor something to load again.
    static let rewritten: Set<String> = ["lang/version.txt"]

    /// The public Windows depots that belong to the app itself: no DLC, no shared redistributables, no other systems.
    static func windowsDepots(_ info: VDF) throws -> [DepotChoice] {
        let depots = (info["appinfo"] ?? info.children.first?.node)?["depots"]
        let all = (depots?.children ?? []).compactMap { entry -> DepotChoice? in
            let d = entry.node
            guard let id = UInt32(entry.key), d["dlcappid"] == nil, d["depotfromapp"] == nil, d["sharedinstall"] == nil else { return nil }
            let os = d["config"]?["oslist"]?.value ?? ""
            guard os.isEmpty || os.contains("windows") else { return nil }
            let language = d["config"]?["language"]?.value ?? ""
            guard language.isEmpty || language == "english" else { return nil }
            let manifest = d["manifests"]?["public"]
            guard let gid = (manifest?["gid"]?.value ?? manifest?.value).flatMap(UInt64.init) else { return nil }
            return DepotChoice(depot: id, manifest: portBuild[id] ?? gid, size: manifest?["size"]?.value.flatMap(Int64.init) ?? 0,
                               download: manifest?["download"]?.value.flatMap(Int64.init) ?? 0)
        }
        if all.isEmpty { throw SteamError.noWindowsDepot }
        return all
    }
}

struct DownloadProgress: Equatable {
    var done: Int64 = 0, total: Int64 = 0, bytesPerSecond: Double = 0
    var fraction: Double { total > 0 ? Double(done) / Double(total) : 0 }
}

/// Downloads depots into a folder. Finished chunks are written to a journal, so a stopped download goes on where it was.
actor DepotDownloader {
    private let steam: SteamConnection
    private let app: UInt32
    private let root: URL, state: URL
    private let workers: Int
    private let rewritten: Set<String>
    private var hosts: [String] = []
    private var failures: [String: Int] = [:]
    private var tokens: [String: String] = [:]

    init(steam: SteamConnection, app: UInt32, root: URL, state: URL, workers: Int = 8, rewritten: Set<String> = GameCatalog.rewritten) {
        self.steam = steam; self.app = app; self.root = root; self.state = state; self.workers = workers; self.rewritten = rewritten
    }

    private struct Job { let depot: UInt32; let key: Data; let file: Int; let chunk: DepotManifest.Chunk; let index: Int }

    func run(_ depots: [DepotChoice], progress: @escaping @Sendable (DownloadProgress) -> Void) async throws {
        let fm = FileManager.default
        try fm.createDirectory(at: root, withIntermediateDirectories: true)
        try fm.createDirectory(at: state, withIntermediateDirectories: true)
        hosts = try await steam.contentServers(for: app)

        var files: [(url: URL, size: UInt64, kept: Bool)] = [], jobs: [Job] = [], total: Int64 = 0
        for d in depots {
            let key = try await steam.depotKey(d.depot, app: app)
            let manifest = try await self.manifest(d, key: key)
            for f in manifest.files {
                let url = root.appending(path: f.path)
                if f.isFolder { try fm.createDirectory(at: url, withIntermediateDirectories: true); continue }
                for c in f.chunks {
                    jobs.append(Job(depot: d.depot, key: key, file: files.count, chunk: c, index: jobs.count))
                    total += Int64(c.size)
                }
                files.append((url, f.size, rewritten.contains(f.path.lowercased())))
            }
        }

        // The journal belongs to exactly this set of manifests.
        let tag = depots.map { "\($0.depot):\($0.manifest)" }.joined(separator: ",") + "/\(jobs.count)"
        let journal = try Journal(url: state.appending(path: "chunks.journal"), tag: tag, count: jobs.count)
        var keep: Set<Int> = []
        for (i, f) in files.enumerated() {
            let size = (try? fm.attributesOfItem(atPath: f.url.path)[.size] as? UInt64) ?? nil
            if size == f.size { continue }
            if f.kept, size != nil, jobs.allSatisfy({ $0.file != i || journal.has($0.index) }) { keep.insert(i); continue }
            for j in jobs where j.file == i { journal.forget(j.index) }
            try fm.createDirectory(at: f.url.deletingLastPathComponent(), withIntermediateDirectories: true)
            if size == nil { guard fm.createFile(atPath: f.url.path, contents: nil) else { throw CocoaError(.fileWriteUnknown) } }
        }
        let left = jobs.filter { !journal.has($0.index) }
        let need = left.reduce(Int64(0)) { $0 + Int64($1.chunk.size) }
        let free = try Self.freeSpace(root)
        guard need + 200_000_000 < free else { throw SteamError.notEnoughSpace(need: need, free: free) }
        for (i, f) in files.enumerated() where !keep.contains(i) {
            let h = try FileHandle(forWritingTo: f.url)
            defer { try? h.close() }
            if try h.seekToEnd() != f.size { try h.truncate(atOffset: f.size) }
        }

        var p = DownloadProgress(done: total - need, total: total)
        progress(p)
        let clock = ContinuousClock()
        var marks: [(ContinuousClock.Instant, Int64)] = [(clock.now, p.done)]
        var shown = clock.now

        try await withThrowingTaskGroup(of: Job.self) { group in
            var queue = left[...]
            func add() {
                guard let j = queue.popFirst() else { return }
                let url = files[j.file].url
                group.addTask {
                    let data = try await self.fetch(j)
                    let h = try FileHandle(forWritingTo: url)
                    defer { try? h.close() }
                    try h.seek(toOffset: j.chunk.offset)
                    try h.write(contentsOf: data)
                    return j
                }
            }
            for _ in 0..<workers { add() }
            while let j = try await group.next() {
                try journal.add(j.index)
                p.done += Int64(j.chunk.size)
                let now = clock.now
                if now - shown > .milliseconds(250) || p.done == p.total {
                    marks.append((now, p.done))
                    while marks.count > 2, now - marks[0].0 > .seconds(6) { marks.removeFirst() }
                    let span = (now - marks[0].0) / .seconds(1)
                    p.bytesPerSecond = span > 0 ? Double(p.done - marks[0].1) / span : 0
                    progress(p); shown = now
                }
                try Task.checkCancellation()
                add()
            }
        }
        try journal.close()
        progress(DownloadProgress(done: total, total: total))
    }

    /// Reads every file back and compares each chunk; damaged chunks are forgotten so that the next run loads them again.
    func check(_ depots: [DepotChoice], progress: @escaping @Sendable (DownloadProgress) -> Void) async throws -> Int {
        hosts = try await steam.contentServers(for: app)
        var bad = 0, index = 0, count = 0, p = DownloadProgress()
        var plan: [(URL, DepotManifest.File)] = []
        for d in depots {
            let key = try await steam.depotKey(d.depot, app: app)
            for f in try await manifest(d, key: key).files where !f.isFolder {
                plan.append((root.appending(path: f.path), f)); count += f.chunks.count
                p.total += f.chunks.reduce(0) { $0 + Int64($1.size) }
            }
        }
        let tag = depots.map { "\($0.depot):\($0.manifest)" }.joined(separator: ",") + "/\(count)"
        let journal = try Journal(url: state.appending(path: "chunks.journal"), tag: tag, count: count)
        for (url, f) in plan {
            let h = try? FileHandle(forReadingFrom: url)
            defer { try? h?.close() }
            for c in f.chunks {
                try Task.checkCancellation()
                let ok = (h != nil && journal.has(index) && rewritten.contains(f.path.lowercased())) || autoreleasepool { () -> Bool in
                    guard let h, (try? h.seek(toOffset: c.offset)) != nil, let d = try? h.read(upToCount: c.size) else { return false }
                    return Data(Insecure.SHA1.hash(data: d)) == c.id
                }
                if ok { try journal.add(index) } else { journal.forget(index); bad += 1 }
                index += 1; p.done += Int64(c.size)
                if index % 16 == 0 { progress(p); await Task.yield() }
            }
        }
        try journal.close()
        return bad
    }

    private static func freeSpace(_ url: URL) throws -> Int64 {
        #if os(iOS)
        if let v = try url.resourceValues(forKeys: [.volumeAvailableCapacityForImportantUsageKey]).volumeAvailableCapacityForImportantUsage, v > 0 { return v }
        #endif
        return Int64(try url.resourceValues(forKeys: [.volumeAvailableCapacityKey]).volumeAvailableCapacity ?? 0)
    }

    private func manifest(_ d: DepotChoice, key: Data) async throws -> DepotManifest {
        let saved = state.appending(path: "\(d.depot)_\(d.manifest).manifest")
        if let data = try? Data(contentsOf: saved), let m = try? DepotManifest(data, key: key) { return m }
        let code = try await steam.manifestCode(app: app, depot: d.depot, manifest: d.manifest)
        let data = try Inflate.zip(try await get("depot/\(d.depot)/manifest/\(d.manifest)/5/\(code)", depot: d.depot))
        let m = try DepotManifest(data, key: key)
        try data.write(to: saved, options: .atomic)
        return m
    }

    private func fetch(_ j: Job) async throws -> Data {
        let id = j.chunk.id.map { String(format: "%02x", $0) }.joined()
        for attempt in 0... {
            let packed = try await get("depot/\(j.depot)/chunk/\(id)", depot: j.depot)
            do { return try await Self.unpack(packed, j) } catch { if attempt == 2 { throw error } } // damaged on the way: ask again
        }
        throw SteamError.badData
    }
    private nonisolated static func unpack(_ data: Data, _ j: Job) async throws -> Data {
        try Chunk.unpack(data, key: j.key, size: j.chunk.size, checksum: j.chunk.checksum)
    }

    /// Tries the servers from the least troubled one, waiting a little longer after each failure.
    private func get(_ path: String, depot: UInt32) async throws -> Data {
        var last: Error = SteamError.noConnection
        for attempt in 0..<6 {
            try Task.checkCancellation()
            let order = hosts.sorted { failures[$0, default: 0] < failures[$1, default: 0] }
            let best = order.prefix { failures[$0, default: 0] == failures[order[0], default: 0] }.prefix(4)
            let host = best.randomElement()!
            var link = "https://\(host)/\(path)"
            if let token = tokens["\(host)/\(depot)"] { link += token }
            guard let url = URL(string: link) else { throw SteamError.badData }
            do { return try await SteamHTTP.get(url) }
            catch let e as SteamError {
                last = e
                if e == .http(403), tokens["\(host)/\(depot)"] == nil {
                    tokens["\(host)/\(depot)"] = (try? await steam.contentToken(app: app, depot: depot, host: host)) ?? ""
                }
                failures[host, default: 0] += 1
                try await Task.sleep(for: .milliseconds(300 << attempt))
            }
        }
        throw last
    }
}

/// One byte per chunk after a line that names the manifests.
private final class Journal {
    private var marks: [UInt8]
    private let handle: FileHandle
    private let start: UInt64

    init(url: URL, tag: String, count: Int) throws {
        let head = Data((tag + "\n").utf8)
        start = UInt64(head.count)
        if let old = try? Data(contentsOf: url), old.count == head.count + count, old.starts(with: head) {
            marks = Array(old.dropFirst(head.count))
        } else {
            marks = Array(repeating: 0, count: count)
            try (head + Data(marks)).write(to: url)
        }
        handle = try FileHandle(forUpdating: url)
    }
    func has(_ i: Int) -> Bool { marks[i] == 1 }
    func add(_ i: Int) throws { if marks[i] != 1 { marks[i] = 1; try put(i) } }
    func forget(_ i: Int) { if marks[i] != 0 { marks[i] = 0; try? put(i) } }
    private func put(_ i: Int) throws { try handle.seek(toOffset: start + UInt64(i)); try handle.write(contentsOf: [marks[i]]) }
    func close() throws { try handle.close() }
}
