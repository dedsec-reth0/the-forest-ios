// The Steam module without an account, on macOS: `steamcheck [folder]`.
// Anonymous access is Steam's own feature for free server files. Nothing here signs in to a person's account.
import Foundation

func check(_ name: String, _ ok: Bool) { print(ok ? "ok   \(name)" : "FAIL \(name)"); if !ok { failed += 1 } }
nonisolated(unsafe) var failed = 0
func refused(_ body: () throws -> Void) -> Bool { do { try body(); return false } catch { return true } }

// Offline
check("proto round trip", try {
    let r = try ProtoReader(ProtoWriter.build { $0.uint(1, 300); $0.int(2, -600); $0.fixed64(3, .max); $0.string(4, "лес") })
    return r.uint(1) == 300 && r.int(2) == -600 && r.uint(3) == .max && r.string(4) == "лес"
}())
check("cut proto is refused", refused { _ = try ProtoReader(Data([0x0A, 0x05, 1])) })
for bad in ["../x", "a/../../x", "/etc/x", "C:\\x", "..\\x", ""] { check("path '\(bad)' is refused", refused { _ = try DepotManifest.safe(bad) }) }
check("path", try DepotManifest.safe("Data\\Mono\\mono.dll") == "Data/Mono/mono.dll")

// The password cipher against a key made here
do {
    let secret = SecKeyCreateRandomKey([kSecAttrKeyType: kSecAttrKeyTypeRSA, kSecAttrKeySizeInBits: 2048] as CFDictionary, nil)!
    let der = [UInt8](SecKeyCopyExternalRepresentation(SecKeyCopyPublicKey(secret)!, nil)! as Data)
    // SEQUENCE(4) INTEGER(4): 257 bytes with a leading zero, then the exponent 65537
    let modulus = der[9..<265].map { String(format: "%02x", $0) }.joined()
    let sealed = try PasswordCipher.encrypt("пароль 123", modulus: modulus, exponent: "010001")
    let open = SecKeyCreateDecryptedData(secret, .rsaEncryptionPKCS1, Data(base64Encoded: sealed)! as CFData, nil) as Data?
    check("password cipher", open == Data("пароль 123".utf8))
    check("a weak key is refused", refused { _ = try PasswordCipher.encrypt("x", modulus: String(repeating: "ab", count: 64), exponent: "010001") })
}

let steam = SteamConnection()
do {
    let a = try await steam.beginApproval()
    check("QR link from Steam", a.link?.absoluteString.hasPrefix("https://s.team/q/") == true)
    var b = a
    check("not approved yet", try await steam.pollApproval(&b) == nil)
    // A made-up name that belongs to nobody: Steam must understand the request and refuse it.
    var refusal: Error?
    do { _ = try await steam.beginApproval(account: "nobody_" + UUID().uuidString.prefix(18).replacingOccurrences(of: "-", with: ""), password: UUID().uuidString) }
    catch { refusal = error }
    check("Steam refuses a wrong password (\(refusal.map { "\($0)" } ?? "no answer"))", refusal as? SteamError == .wrongPassword)
    await steam.close()

    try await steam.signIn(nil, machineID: nil)
    let info = try await steam.appInfo(GameCatalog.app)
    let depots = try GameCatalog.windowsDepots(info)
    print("     The Forest depots:", depots)
    check("Steam says: The Forest is not owned without an account", try await steam.ownsApp(GameCatalog.app, depot: depots[0].depot) == false)
    var key: Error?
    do { _ = try await steam.depotKey(depots[0].depot, app: GameCatalog.app) } catch { key = error }
    check("no key for The Forest without an account", key as? SteamError == .notOwned)

    if CommandLine.arguments.count > 1 {
        let root = URL(filePath: CommandLine.arguments[1])
        let app: UInt32 = 1007 // Steamworks SDK Redist, free for everyone
        let redist = try GameCatalog.windowsDepots(try await steam.appInfo(app))
        print("     test depots:", redist)
        func loader() -> DepotDownloader { DepotDownloader(steam: steam, app: app, root: root.appending(path: "game"), state: root.appending(path: "state")) }
        let t = Task { try await loader().run(redist) { p in if p.fraction > 0.3 { withUnsafeCurrentTask { $0?.cancel() } } } }
        let stopped = await t.result
        if case .failure(let e) = stopped { print("     stopped:", e) }
        nonisolated(unsafe) var first: DownloadProgress?
        try await loader().run(redist) { p in if first == nil { first = p }; if p.fraction == 1 { print("     \(p.total) bytes") } }
        check("goes on after a stop", (first?.done ?? 0) > 0)
        check("every chunk has the SHA-1 from the manifest", try await loader().check(redist) { _ in } == 0)
        let file = try FileManager.default.subpathsOfDirectory(atPath: root.appending(path: "game").path).first { $0.hasSuffix(".dll") }!
        let h = try FileHandle(forUpdating: root.appending(path: "game/\(file)")); try h.seek(toOffset: 100); try h.write(contentsOf: [1, 2, 3, 4]); try h.close()
        check("damage is found", try await loader().check(redist) { _ in } == 1)
        try await loader().run(redist) { _ in }
        check("damage is repaired", try await loader().check(redist) { _ in } == 0)

        // A file the game writes over (another size) is left alone; the same change elsewhere is damage.
        let own = root.appending(path: "game/\(file)")
        try Data("541".utf8).write(to: own)
        let kept = DepotDownloader(steam: steam, app: app, root: root.appending(path: "game"), state: root.appending(path: "state"), rewritten: [file.lowercased()])
        check("a rewritten file is not damage", try await kept.check(redist) { _ in } == 0)
        try await kept.run(redist) { _ in }
        check("a rewritten file is not loaded again", try Data(contentsOf: own) == Data("541".utf8))
        check("elsewhere the same change is damage", try await loader().check(redist) { _ in } > 0)
        try await loader().run(redist) { _ in }
        check("that damage is repaired", try await loader().check(redist) { _ in } == 0)
        try FileManager.default.removeItem(at: own)
        check("a missing file is damage", try await kept.check(redist) { _ in } > 0)
    }
} catch { print("FAIL:", error); failed += 1 }
await steam.close()
exit(failed == 0 ? 0 : 1)
