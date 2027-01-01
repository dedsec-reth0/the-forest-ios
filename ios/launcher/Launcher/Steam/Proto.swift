// The few protobuf wire operations the Steam messages need. Field numbers come from SteamDatabase/Protobufs.
import Foundation

struct ProtoWriter {
    private(set) var data = Data()

    private mutating func varint(_ value: UInt64) {
        var v = value
        while v > 0x7F { data.append(UInt8(v & 0x7F) | 0x80); v >>= 7 }
        data.append(UInt8(v))
    }
    mutating func uint(_ field: Int, _ value: UInt64) { varint(UInt64(field << 3)); varint(value) }
    mutating func int(_ field: Int, _ value: Int) { uint(field, UInt64(bitPattern: Int64(value))) }
    mutating func fixed64(_ field: Int, _ value: UInt64) {
        varint(UInt64(field << 3 | 1))
        withUnsafeBytes(of: value.littleEndian) { data.append(contentsOf: $0) }
    }
    mutating func bytes(_ field: Int, _ value: Data) { varint(UInt64(field << 3 | 2)); varint(UInt64(value.count)); data.append(value) }
    mutating func string(_ field: Int, _ value: String) { bytes(field, Data(value.utf8)) }
    mutating func message(_ field: Int, _ build: (inout ProtoWriter) -> Void) {
        var inner = ProtoWriter(); build(&inner); bytes(field, inner.data)
    }
    static func build(_ body: (inout ProtoWriter) -> Void) -> Data { var w = ProtoWriter(); body(&w); return w.data }
}

/// A parsed message: every field's values in order.
struct ProtoReader {
    enum Value { case number(UInt64), bytes(Data) }
    private var fields: [Int: [Value]] = [:]

    init(_ data: Data) throws {
        var r = ByteReader(data)
        while !r.atEnd {
            let key = try r.varint()
            let field = Int(truncatingIfNeeded: key >> 3)
            switch key & 7 {
            case 0: fields[field, default: []].append(.number(try r.varint()))
            case 1: fields[field, default: []].append(.number(try r.u64()))
            case 5: fields[field, default: []].append(.number(UInt64(try r.u32())))
            case 2:
                let n = try r.varint()
                guard n <= UInt64(r.left) else { throw SteamError.badData }
                fields[field, default: []].append(.bytes(try r.bytes(Int(n))))
            default: throw SteamError.badData
            }
        }
    }
    func uint(_ field: Int) -> UInt64? { if case .number(let v)? = fields[field]?.last { v } else { nil } }
    func int(_ field: Int) -> Int? { uint(field).map { Int(Int64(bitPattern: $0)) } }
    func bytes(_ field: Int) -> Data? { if case .bytes(let v)? = fields[field]?.last { v } else { nil } }
    func string(_ field: Int) -> String? { bytes(field).map { String(decoding: $0, as: UTF8.self) } }
    func messages(_ field: Int) throws -> [ProtoReader] {
        try (fields[field] ?? []).compactMap { if case .bytes(let v) = $0 { try ProtoReader(v) } else { nil } }
    }
    /// A repeated number field, packed or not.
    func uints(_ field: Int) throws -> [UInt64] {
        try (fields[field] ?? []).flatMap { value -> [UInt64] in
            switch value {
            case .number(let v): return [v]
            case .bytes(let d):
                var r = ByteReader(d), all: [UInt64] = []
                while !r.atEnd { all.append(try r.varint()) }
                return all
            }
        }
    }
}

struct ByteReader {
    let data: Data
    private(set) var at: Int
    init(_ data: Data) { self.data = data; at = data.startIndex }
    var left: Int { data.endIndex - at }
    var atEnd: Bool { left == 0 }
    mutating func bytes(_ n: Int) throws -> Data {
        guard n >= 0, n <= left else { throw SteamError.badData }
        defer { at += n }
        return data[at..<at + n]
    }
    private mutating func little<T: FixedWidthInteger>(_: T.Type) throws -> T {
        try bytes(MemoryLayout<T>.size).reversed().reduce(0) { $0 << 8 | T($1) }
    }
    mutating func u16() throws -> UInt16 { try little(UInt16.self) }
    mutating func u32() throws -> UInt32 { try little(UInt32.self) }
    mutating func u64() throws -> UInt64 { try little(UInt64.self) }
    mutating func varint() throws -> UInt64 {
        var v: UInt64 = 0, shift: UInt64 = 0
        while true {
            guard !atEnd, shift < 64 else { throw SteamError.badData }
            let b = data[at]; at += 1
            v |= UInt64(b & 0x7F) << shift
            if b < 0x80 { return v }
            shift += 7
        }
    }
}
