// The only place where anything about the Steam account is kept: this device's Keychain, never synced or backed up.
import Foundation
import Security
import CryptoKit

enum Vault {
    private static let service = "forest.launcher.steam"

    private static func query(_ key: String) -> [CFString: Any] {
        [kSecClass: kSecClassGenericPassword, kSecAttrService: service, kSecAttrAccount: key]
    }
    static func read(_ key: String) -> Data? {
        var q = query(key); q[kSecReturnData] = true
        var out: CFTypeRef?
        return SecItemCopyMatching(q as CFDictionary, &out) == errSecSuccess ? out as? Data : nil
    }
    @discardableResult
    static func write(_ key: String, _ data: Data) -> Bool {
        SecItemDelete(query(key) as CFDictionary)
        var q = query(key)
        q[kSecValueData] = data
        q[kSecAttrAccessible] = kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly
        return SecItemAdd(q as CFDictionary, nil) == errSecSuccess
    }
    static func remove(_ key: String) { SecItemDelete(query(key) as CFDictionary) }

    static var session: SteamSession? {
        get { read("session").flatMap { try? JSONDecoder().decode(SteamSession.self, from: $0) } }
        set { if let newValue, let d = try? JSONEncoder().encode(newValue) { write("session", d) } else { remove("session") } }
    }
    /// Set only after Steam confirmed the purchase for the signed-in account; signing out removes it.
    static var ownershipConfirmed: Bool {
        get { read("owned") != nil }
        set { if newValue { write("owned", Data([1])) } else { remove("owned") } }
    }

    /// Steam expects a stable id of the computer. This one is random and made on first use, not read from the phone.
    static var machineID: Data {
        let seed = read("machine") ?? {
            let d = Data(UUID().uuidString.utf8); write("machine", d); return d
        }()
        var out = Data([0]) + Data("MessageObject\0".utf8)
        for name in ["BB3", "FF2", "3B3"] {
            let hash = Insecure.SHA1.hash(data: seed + Data(name.utf8)).map { String(format: "%02x", $0) }.joined()
            out += Data([1]) + Data("\(name)\0\(hash)\0".utf8)
        }
        return out + Data([8, 8])
    }
}
