// HTTP, AES, inflate, zip and Valve's text format.
import Foundation
import CommonCrypto
import CryptoKit
import Security
import Compression

enum SteamHTTP {
    /// No cookies, no cache: nothing about the account is written to disk by the network stack.
    static let session: URLSession = {
        let c = URLSessionConfiguration.ephemeral
        c.httpMaximumConnectionsPerHost = 8
        c.timeoutIntervalForRequest = 30
        c.httpAdditionalHeaders = ["User-Agent": "Valve/Steam HTTP Client 1.0"]
        c.urlCache = nil
        c.waitsForConnectivity = false
        return URLSession(configuration: c)
    }()

    static func get(_ url: URL) async throws -> Data {
        do {
            let (data, response) = try await session.data(from: url)
            let code = (response as? HTTPURLResponse)?.statusCode ?? 0
            guard code == 200 else { throw SteamError.http(code) }
            return data
        } catch let e as URLError {
            if e.code == .cancelled { throw CancellationError() }
            throw e.code == .timedOut ? SteamError.timedOut : SteamError.noConnection
        }
    }
}

enum DepotCrypto {
    /// Steam's symmetric scheme: the first block is the IV, encrypted with ECB; the rest is CBC with padding.
    static func decrypt(_ data: Data, key: Data) throws -> Data {
        guard data.count >= 32, data.count % 16 == 0, key.count == 32 else { throw SteamError.badData }
        let iv = try run(data.prefix(16), key: key, iv: nil, options: CCOptions(kCCOptionECBMode))
        return try run(data.dropFirst(16), key: key, iv: iv, options: CCOptions(kCCOptionPKCS7Padding))
    }
    private static func run(_ data: Data, key: Data, iv: Data?, options: CCOptions) throws -> Data {
        var out = Data(count: data.count + 16), n = 0
        let room = out.count
        let status = out.withUnsafeMutableBytes { o in data.withUnsafeBytes { d in key.withUnsafeBytes { k in
            func go(_ v: UnsafeRawPointer?) -> CCCryptorStatus {
                CCCrypt(CCOperation(kCCDecrypt), CCAlgorithm(kCCAlgorithmAES), options, k.baseAddress, 32, v, d.baseAddress, d.count, o.baseAddress, room, &n)
            }
            return iv?.withUnsafeBytes { go($0.baseAddress) } ?? go(nil)
        } } }
        guard status == kCCSuccess else { throw SteamError.badData }
        return out.prefix(n)
    }
}

/// The password for Steam's own sign-in: RSA with PKCS#1 padding, base64.
enum PasswordCipher {
    static func encrypt(_ password: String, modulus: String, exponent: String) throws -> String {
        func number(_ hex: String) throws -> [UInt8] {
            let digits = Array((hex.count % 2 == 0 ? hex : "0" + hex).utf8)
            var out: [UInt8] = []
            for i in stride(from: 0, to: digits.count, by: 2) {
                guard let b = UInt8(String(decoding: digits[i...i + 1], as: UTF8.self), radix: 16) else { throw SteamError.badData }
                if !out.isEmpty || b != 0 { out.append(b) }
            }
            guard let first = out.first else { throw SteamError.badData }
            return first >= 0x80 ? [0] + out : out // DER integers are signed
        }
        func der(_ tag: UInt8, _ body: [UInt8]) -> [UInt8] {
            if body.count < 128 { return [tag, UInt8(body.count)] + body }
            var n = body.count, size: [UInt8] = []
            while n > 0 { size.insert(UInt8(n & 0xFF), at: 0); n >>= 8 }
            return [tag, 0x80 | UInt8(size.count)] + size + body
        }
        let m = try number(modulus)
        guard m.count >= 256 else { throw SteamError.badData } // Steam's keys have 2048 bits; never accept a weak one
        let data = Data(der(0x30, der(2, m) + der(2, try number(exponent))))
        let traits = [kSecAttrKeyType: kSecAttrKeyTypeRSA, kSecAttrKeyClass: kSecAttrKeyClassPublic] as CFDictionary
        guard let key = SecKeyCreateWithData(data as CFData, traits, nil),
              let out = SecKeyCreateEncryptedData(key, .rsaEncryptionPKCS1, Data(password.utf8) as CFData, nil) else { throw SteamError.badData }
        return (out as Data).base64EncodedString()
    }
}

enum Inflate {
    static func raw(_ data: Data, size: Int) throws -> Data {
        guard size > 0 else { return Data() }
        guard size <= 512 << 20 else { throw SteamError.badData }
        var out = Data(count: size)
        let n = out.withUnsafeMutableBytes { o in data.withUnsafeBytes { d in
            compression_decode_buffer(o.bindMemory(to: UInt8.self).baseAddress!, size, d.bindMemory(to: UInt8.self).baseAddress!, d.count, nil, COMPRESSION_ZLIB)
        } }
        guard n == size else { throw SteamError.badData }
        return out
    }
    static func gzip(_ data: Data, size: Int?) throws -> Data {
        var r = ByteReader(data)
        let head = Array(try r.bytes(10))
        guard head[0] == 0x1F, head[1] == 0x8B, head[2] == 8, data.count > 18 else { throw SteamError.badData }
        let flags = head[3]
        if flags & 4 != 0 { _ = try r.bytes(Int(try r.u16())) }
        for bit: UInt8 in [8, 16] where flags & bit != 0 { while try r.bytes(1).first != 0 {} }
        if flags & 2 != 0 { _ = try r.bytes(2) }
        var tail = ByteReader(data.suffix(4))
        let stored = Int(try tail.u32())
        guard size == nil || size == stored else { throw SteamError.badData }
        return try raw(try r.bytes(r.left - 8), size: stored)
    }
    /// The first file of a zip archive.
    static func zip(_ data: Data) throws -> Data {
        // The sizes in the central directory are always filled in; the local header may leave them out.
        guard let end = data.range(of: Data([0x50, 0x4B, 5, 6]), options: .backwards) else { throw SteamError.badData }
        var e = ByteReader(data[end.lowerBound...]); _ = try e.bytes(16)
        let directory = Int(try e.u32())
        guard directory < data.count else { throw SteamError.badData }
        var c = ByteReader(data.dropFirst(directory))
        guard try c.u32() == 0x0201_4B50 else { throw SteamError.badData }
        _ = try c.bytes(6)
        let method = try c.u16(); _ = try c.bytes(8)
        let packed = Int(try c.u32()), size = Int(try c.u32()); _ = try c.bytes(14)
        let local = Int(try c.u32())
        guard local < data.count else { throw SteamError.badData }
        var l = ByteReader(data.dropFirst(local)); _ = try l.bytes(26)
        let name = Int(try l.u16()), extra = Int(try l.u16()); _ = try l.bytes(name + extra)
        let body = try l.bytes(packed)
        return method == 0 ? Data(body) : try raw(body, size: size)
    }
}

enum Chunk {
    /// Decrypts, unpacks and checks one chunk.
    static func unpack(_ data: Data, key: Data, size: Int, checksum: UInt32) throws -> Data {
        guard size >= 0, size <= 64 << 20 else { throw SteamError.badData }
        let plain = try DepotCrypto.decrypt(data, key: key)
        var out: Data
        if plain.starts(with: Array("VSZa".utf8)) {
            guard plain.count > 23 else { throw SteamError.badData }
            out = Data(count: size)
            let body = plain.dropFirst(8).dropLast(15)
            let n = decode(body, into: &out) { forest_zstd_decode($0, $1, $2, $3) }
            guard n == size else { throw SteamError.badData }
        } else if plain.starts(with: Array("VZa".utf8)) {
            guard plain.count > 22 else { throw SteamError.badData }
            out = Data(count: size)
            let props = Array(plain.dropFirst(7).prefix(5)), body = plain.dropFirst(12).dropLast(10)
            let n = decode(body, into: &out) { forest_lzma_decode(props, $0, $1, $2, $3) }
            guard n == size else { throw SteamError.badData }
        } else if plain.starts(with: [0x50, 0x4B, 3, 4]) {
            out = try Inflate.zip(plain)
        } else { throw SteamError.badData }
        guard out.count == size, adler(out) == checksum else { throw SteamError.badData }
        return out
    }
    private static func decode(_ body: Data, into out: inout Data,
                               _ f: (UnsafePointer<UInt8>?, Int, UnsafeMutablePointer<UInt8>?, Int) -> Int) -> Int {
        let room = out.count
        return out.withUnsafeMutableBytes { o in body.withUnsafeBytes { b in
            f(b.bindMemory(to: UInt8.self).baseAddress, b.count, o.bindMemory(to: UInt8.self).baseAddress, room)
        } }
    }
    static func adler(_ data: Data) -> UInt32 {
        data.withUnsafeBytes { forest_adler32($0.bindMemory(to: UInt8.self).baseAddress, $0.count) }
    }
}

/// Valve's KeyValues text ("key" "value" / "key" { ... }).
struct VDF {
    var value: String?
    struct Entry { let key: String; let node: VDF }
    var children: [Entry] = []
    subscript(_ key: String) -> VDF? { children.first { $0.key.lowercased() == key.lowercased() }?.node }

    private init() {}
    init(text: String) throws {
        var i = Array(text.utf8)[...]
        self = try VDF.block(&i, depth: 0)
    }
    private static func block(_ s: inout ArraySlice<UInt8>, depth: Int) throws -> VDF {
        guard depth < 64 else { throw SteamError.badData }
        var node = VDF()
        while let c = next(&s) {
            if c == UInt8(ascii: "}") { s.removeFirst(); return node }
            let key = try string(&s)
            guard let v = next(&s) else { throw SteamError.badData }
            if v == UInt8(ascii: "{") { s.removeFirst(); node.children.append(Entry(key: key, node: try block(&s, depth: depth + 1))) }
            else { var leaf = VDF(); leaf.value = try string(&s); node.children.append(Entry(key: key, node: leaf)) }
        }
        return node
    }
    private static func next(_ s: inout ArraySlice<UInt8>) -> UInt8? {
        while let c = s.first, c <= 32 { s.removeFirst() }
        return s.first
    }
    private static func string(_ s: inout ArraySlice<UInt8>) throws -> String {
        guard s.first == UInt8(ascii: "\"") else { throw SteamError.badData }
        s.removeFirst()
        var out: [UInt8] = []
        while let c = s.popFirst() {
            if c == UInt8(ascii: "\"") { return String(decoding: out, as: UTF8.self) }
            if c == UInt8(ascii: "\\"), let e = s.popFirst() { out.append(e == UInt8(ascii: "n") ? 10 : e == UInt8(ascii: "t") ? 9 : e) } else { out.append(c) }
        }
        throw SteamError.badData
    }
}
