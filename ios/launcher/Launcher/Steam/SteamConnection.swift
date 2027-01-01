// A connection to a Steam connection manager (CM) over a secure WebSocket: framing, jobs, heartbeat, sign-in.
import Foundation
import CommonCrypto

struct SteamSession: Codable, Equatable {
    var account: String
    var refreshToken: String
}

actor SteamConnection {
    enum Message: UInt32 {
        case multi = 1, serviceResponse = 147, serviceCall = 151, heartbeat = 703, logonResponse = 751, loggedOff = 757
        case ownershipTicket = 857, ownershipTicketResponse = 858
        case depotKey = 5438, depotKeyResponse = 5439, logon = 5514
        case productInfo = 8903, productInfoResponse = 8904
        case serviceCallNoAuth = 9804, hello = 9805
    }
    struct Reply { let result: Int?; let body: ProtoReader }

    private static let protocolVersion: UInt64 = 65581
    private static let proto: UInt32 = 0x8000_0000

    private var socket: URLSessionWebSocketTask?
    private var nextJob: UInt64 = 1
    private var jobs: [UInt64: AsyncThrowingStream<Reply, Error>.Continuation] = [:]
    private var logonWaiter: AsyncThrowingStream<Reply, Error>.Continuation?
    private var steamID: UInt64 = 0
    private var sessionID = 0
    private var heartbeat: Task<Void, Never>?
    private(set) var signedIn = false
    private(set) var cell = 0
    var isOpen: Bool { socket != nil }

    // MARK: Connecting

    func connect() async throws {
        if socket != nil { return }
        let url = URL(string: "https://api.steampowered.com/ISteamDirectory/GetCMListForConnect/v1/?cellid=0&cmtype=websockets&maxcount=8")!
        struct List: Decodable {
            struct Server: Decodable { let endpoint: String; let realm: String? }
            struct Body: Decodable { let serverlist: [Server] }
            let response: Body
        }
        let data: Data
        do { data = try await SteamHTTP.get(url) } catch is SteamError { throw SteamError.noConnection }
        let servers = try JSONDecoder().decode(List.self, from: data).response.serverlist
            .filter { $0.realm == nil || $0.realm == "steamglobal" }
        for server in servers.prefix(4) {
            guard let url = URL(string: "wss://\(server.endpoint)/cmsocket/") else { continue }
            let task = SteamHTTP.session.webSocketTask(with: url)
            task.maximumMessageSize = 64 << 20
            task.resume()
            socket = task
            do {
                try await send(.hello, ProtoWriter.build { $0.uint(1, Self.protocolVersion) })
                Task { await self.receive(from: task) }
                return
            } catch { task.cancel(); socket = nil }
        }
        throw SteamError.noConnection
    }

    func close() { drop(SteamError.noConnection) }

    private func drop(_ error: Error) {
        heartbeat?.cancel(); heartbeat = nil
        socket?.cancel(with: .normalClosure, reason: nil); socket = nil
        signedIn = false; steamID = 0; sessionID = 0
        let waiting = jobs; jobs = [:]
        waiting.values.forEach { $0.finish(throwing: error) }
        logonWaiter?.finish(throwing: error); logonWaiter = nil
    }

    private func receive(from task: URLSessionWebSocketTask) async {
        while socket === task {
            do {
                if case .data(let data) = try await task.receive() { try handle(data) }
            } catch {
                if socket === task { drop(SteamError.noConnection) }
                return
            }
        }
    }

    // MARK: Messages

    private func send(_ message: Message, _ body: Data, job: UInt64? = nil, method: String? = nil) async throws {
        guard let socket else { throw SteamError.noConnection }
        let header = ProtoWriter.build {
            $0.fixed64(1, steamID)
            $0.int(2, sessionID)
            if let job { $0.fixed64(10, job) }
            if let method { $0.string(12, method) }
            if message == .serviceCall || message == .serviceCallNoAuth { $0.uint(32, 1) } // realm: the global Steam
        }
        var packet = Data()
        for v in [message.rawValue | Self.proto, UInt32(header.count)] { withUnsafeBytes(of: v.littleEndian) { packet.append(contentsOf: $0) } }
        packet.append(header); packet.append(body)
        try await socket.send(.data(packet))
    }

    private func handle(_ packet: Data) throws {
        var r = ByteReader(packet)
        let raw = try r.u32()
        guard raw & Self.proto != 0, let message = Message(rawValue: raw & ~Self.proto) else { return }
        let header = try ProtoReader(try r.bytes(Int(try r.u32())))
        let body = try ProtoReader(try r.bytes(r.left))
        switch message {
        case .multi:
            guard var inner = body.bytes(2) else { return }
            if let size = body.uint(1), size > 0 { inner = try Inflate.gzip(inner, size: Int(size)) }
            var m = ByteReader(inner)
            while !m.atEnd { try handle(try m.bytes(Int(try m.u32()))) }
        case .logonResponse:
            steamID = header.uint(1) ?? steamID
            sessionID = header.int(2) ?? 0
            logonWaiter?.yield(Reply(result: body.int(1), body: body)); logonWaiter = nil
        case .loggedOff:
            drop(SteamError.steam(body.int(1) ?? 2))
        default:
            guard let job = header.uint(11) else { return }
            jobs[job]?.yield(Reply(result: header.int(13), body: body))
        }
    }

    /// Sends a request and gives its replies until `done` accepts one.
    private func request(_ message: Message, _ body: Data, method: String? = nil, timeout: Double = 20,
                         until done: (Reply) throws -> Bool = { _ in true }) async throws {
        let job = nextJob; nextJob += 1
        let (stream, continuation) = AsyncThrowingStream<Reply, Error>.makeStream()
        jobs[job] = continuation
        let timer = Task { try await Task.sleep(for: .seconds(timeout)); continuation.finish(throwing: SteamError.timedOut) }
        defer { timer.cancel(); jobs[job] = nil }
        try await send(message, body, job: job, method: method)
        for try await reply in stream where try done(reply) { return }
        throw Task.isCancelled ? CancellationError() : SteamError.noConnection
    }

    private func reply(_ message: Message, _ body: Data, method: String? = nil, timeout: Double = 20) async throws -> Reply {
        var result: Reply?
        try await request(message, body, method: method, timeout: timeout) { result = $0; return true }
        return result!
    }

    func call(_ method: String, authorized: Bool = true, _ build: (inout ProtoWriter) -> Void) async throws -> ProtoReader {
        let r = try await reply(authorized ? .serviceCall : .serviceCallNoAuth, ProtoWriter.build(build), method: method)
        if let code = r.result, code != 1 { throw SteamError.steam(code) }
        return r.body
    }

    // MARK: Signing in

    /// Signs in with the token Steam gave after the person approved it, or without an account (free server files, used by tests).
    func signIn(_ session: SteamSession?, machineID: Data?) async throws {
        try await connect()
        if signedIn { return }
        let (stream, continuation) = AsyncThrowingStream<Reply, Error>.makeStream()
        logonWaiter = continuation
        steamID = session == nil ? 0x01A0_0000_0000_0000 : 0x0110_0001_0000_0000
        let body = ProtoWriter.build {
            $0.uint(1, Self.protocolVersion)
            $0.uint(3, 0)
            $0.uint(5, 1771)
            $0.string(6, "english")
            $0.int(7, SteamConnection.osType)
            if let machineID { $0.bytes(30, machineID) }
            if let session {
                $0.uint(8, 1)
                $0.string(50, session.account)
                $0.string(96, SteamConnection.deviceName)
                $0.uint(102, 1)
                $0.string(108, session.refreshToken)
            }
        }
        let timer = Task { try await Task.sleep(for: .seconds(20)); continuation.finish(throwing: SteamError.timedOut) }
        defer { timer.cancel() }
        try await send(.logon, body)
        for try await r in stream {
            let code = r.result ?? 2
            guard code == 1 else {
                drop(SteamError.noConnection)
                // InvalidPassword, AccessDenied, Expired, Revoked, InvalidSignature: the token no longer works.
                throw [5, 15, 26, 27, 121].contains(code) ? SteamError.signInExpired : SteamError.steam(code)
            }
            cell = r.body.int(6) == nil ? 0 : r.body.int(7) ?? 0
            signedIn = true
            beat(every: max(5, r.body.int(3) ?? 9))
            return
        }
        throw SteamError.noConnection
    }

    private func beat(every seconds: Int) {
        heartbeat?.cancel()
        heartbeat = Task { [weak self] in
            while !Task.isCancelled {
                try? await Task.sleep(for: .seconds(seconds))
                if Task.isCancelled { return }
                try? await self?.send(.heartbeat, Data())
            }
        }
    }

    static let deviceName = "The Forest: iPhone launcher"
    static let osType = -600 // EOSType.IOSUnknown

    // MARK: What the account may download

    /// Steam's own answer to "does this account own the app". There is no other source and no fallback.
    func ownsApp(_ app: UInt32, depot: UInt32) async throws -> Bool {
        let r: Reply
        do { r = try await reply(.ownershipTicket, ProtoWriter.build { $0.uint(1, UInt64(app)) }, timeout: 8) }
        catch SteamError.timedOut {
            // Steam may stay silent about an app the account does not own. Then a refused key says it clearly;
            // a granted one proves nothing here, so the question stays unanswered.
            do { _ = try await depotKey(depot, app: app) } catch SteamError.notOwned { return false }
            throw SteamError.timedOut
        }
        guard let code = r.body.int(1) else { throw SteamError.badData }
        switch code {
        case 1: return !(r.body.bytes(3) ?? Data()).isEmpty
        case 5, 8, 9, 15: return false // AccessDenied and the like
        default: throw SteamError.steam(code)
        }
    }

    func depotKey(_ depot: UInt32, app: UInt32) async throws -> Data {
        let r = try await reply(.depotKey, ProtoWriter.build { $0.uint(1, UInt64(depot)); $0.uint(2, UInt64(app)) })
        switch r.body.int(1) ?? 2 {
        case 1:
            guard let key = r.body.bytes(3), key.count == 32 else { throw SteamError.badData }
            return key
        case 15, 5, 40: throw SteamError.notOwned
        case let code: throw SteamError.steam(code)
        }
    }

    func appInfo(_ app: UInt32) async throws -> VDF {
        var text: Data?, link: URL?
        let body = ProtoWriter.build { $0.message(2) { $0.uint(1, UInt64(app)) } }
        try await request(.productInfo, body, timeout: 30) { reply in
            if let info = try reply.body.messages(1).first(where: { $0.uint(1) == UInt64(app) }) {
                text = info.bytes(5)
                if text == nil, let host = reply.body.string(8), let sha = info.bytes(4) {
                    let hex = sha.map { String(format: "%02x", $0) }.joined()
                    link = URL(string: "https://\(host)/appinfo/\(app)/sha/\(hex).txt.gz")
                }
            }
            return reply.body.uint(6) != 1
        }
        if text == nil, let link {
            let packed = try await SteamHTTP.get(link)
            text = packed.starts(with: [0x1F, 0x8B]) ? try Inflate.gzip(packed, size: nil) : packed
        }
        guard let text else { throw SteamError.badData }
        return try VDF(text: String(decoding: text.prefix { $0 != 0 }, as: UTF8.self))
    }

    func manifestCode(app: UInt32, depot: UInt32, manifest: UInt64) async throws -> UInt64 {
        let r = try await call("ContentServerDirectory.GetManifestRequestCode#1") {
            $0.uint(1, UInt64(app)); $0.uint(2, UInt64(depot)); $0.uint(3, manifest); $0.string(4, "public")
        }
        guard let code = r.uint(1), code != 0 else { throw SteamError.notOwned }
        return code
    }

    func contentServers(for app: UInt32) async throws -> [String] {
        let cell = self.cell
        let r = try await call("ContentServerDirectory.GetServersForSteamPipe#1") { $0.uint(1, UInt64(cell)); $0.uint(2, 20) }
        let hosts = try r.messages(1).filter { s in
            let apps = try s.uints(13)
            return ["CDN", "SteamCache"].contains(s.string(1) ?? "") && s.uint(7) != 1 && s.uint(10) != 1
                && s.string(12) != "none" && s.string(12) != "unavailable" && (apps.isEmpty || apps.contains(UInt64(app)))
        }.sorted { ($0.int(4) ?? 100) < ($1.int(4) ?? 100) }.compactMap { $0.string(9) ?? $0.string(8) }
        if hosts.isEmpty { throw SteamError.noConnection }
        return hosts
    }

    func contentToken(app: UInt32, depot: UInt32, host: String) async throws -> String {
        try await call("ContentServerDirectory.GetCDNAuthToken#1") {
            $0.uint(1, UInt64(depot)); $0.string(2, host); $0.uint(3, UInt64(app))
        }.string(1) ?? ""
    }

    // MARK: Approval in the Steam app

    /// EAuthSessionGuardType: how Steam lets the person confirm a sign-in.
    enum Guard: Int { case none = 1, emailCode = 2, appCode = 3, appApproval = 4, emailLink = 5 }

    /// A sign-in that waits for the person. `link` is there only for the QR code.
    struct Approval { var client: UInt64; let request: Data; var link: URL?; let interval: Double; var steamID: UInt64 = 0; var guards: [Guard] = [] }

    private static func interval(_ bits: UInt64?) -> Double {
        min(max(bits.map { Double(Float(bitPattern: UInt32(truncatingIfNeeded: $0))) } ?? 5, 2), 15)
    }
    private static func device(_ w: inout ProtoWriter) { w.string(1, deviceName); w.uint(2, 1); w.int(3, osType) }

    /// Steam's sign-in by name and password. The password is encrypted with the key Steam gives for this one attempt and goes
    /// nowhere else; nothing here keeps it.
    func beginApproval(account: String, password: String) async throws -> Approval {
        try await connect()
        let key = try await call("Authentication.GetPasswordRSAPublicKey#1", authorized: false) { $0.string(1, account) }
        guard let modulus = key.string(1), let exponent = key.string(2), let time = key.uint(3) else { throw SteamError.badData }
        let sealed = try PasswordCipher.encrypt(password, modulus: modulus, exponent: exponent)
        let r: ProtoReader
        do {
            r = try await call("Authentication.BeginAuthSessionViaCredentials#1", authorized: false) {
                $0.string(2, account)
                $0.string(3, sealed)
                $0.uint(4, time)
                $0.uint(5, 1)
                $0.uint(6, 1)
                $0.uint(7, 1)
                $0.string(8, "Client")
                $0.message(9) { Self.device(&$0) }
            }
        } catch SteamError.steam(5) { throw SteamError.wrongPassword }
        guard let client = r.uint(1), let request = r.bytes(2) else { throw SteamError.badData }
        return Approval(client: client, request: request, link: nil, interval: Self.interval(r.uint(3)), steamID: r.uint(5) ?? 0,
                        guards: try r.messages(4).compactMap { $0.int(1).flatMap(Guard.init) })
    }

    /// A Steam Guard code from the app or from the mail.
    func send(code: String, kind: Guard, for a: Approval) async throws {
        do {
            _ = try await call("Authentication.UpdateAuthSessionWithSteamGuardCode#1", authorized: false) {
                $0.uint(1, a.client); $0.fixed64(2, a.steamID); $0.string(3, code); $0.uint(4, UInt64(kind.rawValue))
            }
        } catch SteamError.steam(29) { // already approved in the app: the next poll brings the token
        } catch SteamError.steam(let e) where e == 65 || e == 88 { throw SteamError.wrongCode }
    }

    func beginApproval() async throws -> Approval {
        try await connect()
        let r = try await call("Authentication.BeginAuthSessionViaQR#1", authorized: false) {
            $0.string(1, Self.deviceName)
            $0.uint(2, 1)
            $0.message(3) { Self.device(&$0) }
            $0.string(4, "Client")
        }
        guard let client = r.uint(1), let link = r.string(2).flatMap(URL.init(string:)), link.scheme == "https", link.host() == "s.team",
              let request = r.bytes(3) else { throw SteamError.badData }
        return Approval(client: client, request: request, link: link, interval: Self.interval(r.uint(4)))
    }

    /// nil while the person has not approved yet. The link changes about every half minute.
    func pollApproval(_ approval: inout Approval) async throws -> SteamSession? {
        let a = approval
        let r = try await call("Authentication.PollAuthSessionStatus#1", authorized: false) { $0.uint(1, a.client); $0.bytes(2, a.request) }
        if let client = r.uint(1), client != 0 { approval.client = client }
        if let link = r.string(2).flatMap(URL.init(string:)), link.scheme == "https", link.host() == "s.team" { approval.link = link }
        guard let token = r.string(3), !token.isEmpty, let account = r.string(6), !account.isEmpty else { return nil }
        return SteamSession(account: account, refreshToken: token)
    }
}
