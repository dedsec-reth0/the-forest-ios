import Network
import Observation
import UIKit

@MainActor @Observable
final class LauncherModel {
    enum Stage: Equatable {
        case starting
        case signedOut
        case password                   // the form
        case approving(link: URL?)      // the QR code
        case confirming(app: Bool, code: SteamConnection.Guard?)
        case working(String)            // a short wait with nothing to press
        case ready                      // owned, not downloaded
        case downloading(DownloadProgress)
        case paused(DownloadProgress)
        case checking(DownloadProgress)
        case installed
    }
    private(set) var stage: Stage = .starting
    var problem: String?
    var askMobileData = false
    private(set) var account: String?
    private(set) var depots: [DepotChoice] = []

    private let steam = SteamConnection()
    private var job: Task<Void, Never>?
    private var approval: SteamConnection.Approval?
    private var goOnWhenActive = false
    private var background = UIBackgroundTaskIdentifier.invalid
    private let network = NWPathMonitor()

    var downloadSize: Int64 { depots.reduce(0) { $0 + $1.download } }
    var diskSize: Int64 { depots.reduce(0) { $0 + $1.size } }

    func start() async {
        guard stage == .starting else { return }
        network.start(queue: .global())
        #if DEBUG
        if demo() { return }
        #endif
        guard let session = Vault.session else { stage = .signedOut; return }
        account = session.account
        if Vault.ownershipConfirmed, FileManager.default.fileExists(atPath: GameFolders.installed.path) {
            stage = .installed
            if let failure = GameLog.failure { problem = "Прошлый запуск закончился ошибкой. Отправьте журнал.\n\(failure)" }
            return
        }
        await open(session)
    }

    // MARK: Sign-in

    func askPassword() { problem = nil; stage = .password }

    /// The password is only passed on to Steam: it is in no property, file or log.
    func signIn(account: String, password: String) {
        problem = nil
        stage = .working("Связываюсь со Steam")
        begin { [steam] in try await steam.beginApproval(account: account, password: password) }
    }

    func signInWithCode() {
        problem = nil
        stage = .approving(link: nil)
        begin { [steam] in try await steam.beginApproval() }
    }

    func send(code: String) {
        guard let approval, case .confirming(_, let kind?) = stage else { return }
        problem = nil
        Task {
            do { try await steam.connect(); try await steam.send(code: code.trimmingCharacters(in: .whitespaces).uppercased(), kind: kind, for: approval) }
            catch { problem = (error as? SteamError)?.errorDescription ?? error.localizedDescription }
        }
    }

    /// Opens the Steam app itself. Both links belong to it by Valve's own association files; a browser would be of no use here.
    func openSteam() {
        var link = URL(string: "https://store.steampowered.com/")!
        if case .approving(let qr?) = stage { link = qr }
        UIApplication.shared.open(link, options: [.universalLinksOnly: true]) { [weak self] opened in
            if !opened { self?.problem = "iPhone не открыл приложение Steam по ссылке. Откройте его сами с экрана «Домой»." }
        }
    }

    private func begin(_ start: @escaping @Sendable () async throws -> SteamConnection.Approval) {
        job?.cancel()
        job = Task {
            do {
                var a = try await start()
                try Task.checkCancellation()
                approval = a
                if let link = a.link { stage = .approving(link: link) } else {
                    let code: SteamConnection.Guard? = a.guards.contains(.appCode) ? .appCode : a.guards.contains(.emailCode) ? .emailCode : nil
                    stage = a.guards.contains(.none) ? .working("Вхожу в Steam") : .confirming(app: a.guards.contains(.appApproval), code: code)
                }
                while true {
                    try await Task.sleep(for: .seconds(a.interval))
                    do {
                        try await steam.connect() // the connection may have closed while the Steam app was in front
                        let session = try await steam.pollApproval(&a)
                        try Task.checkCancellation()
                        if let session {
                            approval = nil
                            await steam.close() // that connection had no account; the account gets its own
                            Vault.session = session
                            guard Vault.session != nil else { fail("iPhone не дал сохранить вход в Связке ключей. Переустановите приложение и попробуйте ещё раз."); return }
                            account = session.account
                            await open(session)
                            return
                        }
                        approval = a
                        if let link = a.link, stage != .approving(link: link) { stage = .approving(link: link) }
                    } catch let e as SteamError where e == .noConnection || e == .timedOut {
                        await steam.close() // it may be dead without knowing it after a while in the background
                    }
                }
            } catch is CancellationError {}
            catch {
                if Task.isCancelled { return }
                if case .steam(let code)? = error as? SteamError, [9, 27].contains(code) {
                    fail("Время на подтверждение вышло или вход отклонён. Попробуйте ещё раз.")
                } else { fail(error) }
            }
        }
    }

    func cancelSignIn() { job?.cancel(); approval = nil; problem = nil; stage = .signedOut; Task { await steam.close() } }

    func signOut() {
        job?.cancel()
        Vault.session = nil; Vault.ownershipConfirmed = false
        account = nil; depots = []; problem = nil; goOnWhenActive = false
        stage = .signedOut
        Task { await steam.close() }
    }

    /// Signs in with the saved token, asks Steam whether the game is owned, and finds its files.
    private func open(_ session: SteamSession) async {
        stage = .working("Проверяю покупку в Steam")
        do {
            try await prepare(session)
            stage = savedProgress().map(Stage.paused) ?? .ready
        } catch { fail(error) }
    }

    private func prepare(_ session: SteamSession) async throws {
        try await steam.signIn(session, machineID: Vault.machineID)
        guard try await steam.ownsApp(GameCatalog.app, depot: GameCatalog.depot) else {
            Vault.ownershipConfirmed = false
            throw SteamError.notOwned
        }
        Vault.ownershipConfirmed = true
        if depots.isEmpty { depots = try GameCatalog.windowsDepots(try await steam.appInfo(GameCatalog.app)) }
    }

    // MARK: Download

    func download(mobileDataAllowed: Bool = false) {
        if network.currentPath.isExpensive, !mobileDataAllowed { askMobileData = true; return }
        guard let session = Vault.session else { stage = .signedOut; return }
        problem = nil
        if case .paused(let p) = stage { stage = .downloading(p) } else { stage = .downloading(DownloadProgress(total: diskSize)) }
        run { [self] in
            try await prepare(session)
            try GameFolders.prepare()
            try await downloader().run(depots) { p in Task { @MainActor in self.show(p) } }
            try JSONEncoder().encode(depots).write(to: GameFolders.installed, options: .atomic)
            UserDefaults.standard.removeObject(forKey: "progress")
            stage = .installed
        }
    }

    func pause() { goOnWhenActive = false; job?.cancel() }

    func checkFiles() {
        guard let session = Vault.session else { stage = .signedOut; return }
        problem = nil
        stage = .checking(DownloadProgress())
        run { [self] in
            try await prepare(session)
            let bad = try await downloader().check(depots) { p in Task { @MainActor in if case .checking = self.stage { self.stage = .checking(p) } } }
            if bad == 0 { stage = .installed; problem = "Все файлы целые."; return }
            try? FileManager.default.removeItem(at: GameFolders.installed)
            stage = .downloading(DownloadProgress(total: diskSize))
            try await downloader().run(depots) { p in Task { @MainActor in self.show(p) } }
            try JSONEncoder().encode(depots).write(to: GameFolders.installed, options: .atomic)
            stage = .installed; problem = "Повреждённые файлы загружены заново."
        }
    }

    func deleteGame() {
        for url in [GameFolders.game, GameFolders.state] { try? FileManager.default.removeItem(at: url) } // saves stay
        UserDefaults.standard.removeObject(forKey: "progress")
        guard let session = Vault.session else { stage = .signedOut; return }
        Task { await open(session) }
    }

    private func downloader() -> DepotDownloader {
        DepotDownloader(steam: steam, app: GameCatalog.app, root: GameFolders.game, state: GameFolders.state)
    }

    private func show(_ p: DownloadProgress) {
        guard case .downloading = stage else { return }
        stage = .downloading(p)
        UserDefaults.standard.set([p.done, p.total], forKey: "progress")
    }

    private func savedProgress() -> DownloadProgress? {
        guard let v = UserDefaults.standard.array(forKey: "progress") as? [Int64], v.count == 2, v[0] > 0 else { return nil }
        return DownloadProgress(done: v[0], total: v[1])
    }

    private func run(_ work: @escaping @MainActor () async throws -> Void) {
        let before = job
        job?.cancel()
        UIApplication.shared.isIdleTimerDisabled = true
        job = Task {
            await before?.value // the stopped one has to let go of the files first
            do { try await work() }
            catch is CancellationError { stopped() }
            catch { if Task.isCancelled { stopped() } else { stopped(); fail(error) } }
            if !Task.isCancelled || !goOnWhenActive { UIApplication.shared.isIdleTimerDisabled = false }
            endBackground()
        }
    }

    private func stopped() {
        switch stage {
        case .downloading(let p): stage = .paused(p)
        case .checking: stage = .installed
        default: break
        }
    }

    // MARK: Play

    var canPlay: Bool { stage == .installed && Vault.ownershipConfirmed }

    func play() {
        guard canPlay else { return }
        guard GameEntry.isLinked else {
            problem = "Файлы игры на месте. Сам порт для iPhone ещё не готов, поэтому запускать пока нечего."
            return
        }
        if let code = GameEntry.start(game: GameFolders.game, saves: GameFolders.saves), code != 0 { problem = code == 2 ? "В папке игры нет TheForest32.exe. Откройте меню аккаунта и выберите «Проверить файлы»." : "Игра не запустилась, ошибка \(code)." }
    }

    // MARK: App state

    func sceneChanged(active: Bool) {
        if active {
            endBackground()
            if goOnWhenActive { goOnWhenActive = false; download(mobileDataAllowed: true) }
            return
        }
        var busy = false
        switch stage { case .downloading, .approving, .confirming: busy = true; default: break }
        guard busy, background == .invalid else { return }
        // iOS gives a little time in the background; after that the download pauses and goes on when the app is open again.
        background = UIApplication.shared.beginBackgroundTask { [weak self] in
            MainActor.assumeIsolated {
                guard let self else { return }
                if case .downloading = self.stage { self.goOnWhenActive = true; self.job?.cancel() }
                self.endBackground()
            }
        }
    }

    private func endBackground() {
        if background != .invalid { UIApplication.shared.endBackgroundTask(background); background = .invalid }
    }

    private func fail(_ error: Error) {
        if error is CancellationError { return }
        if error as? SteamError == .signInExpired { signOut() }
        fail((error as? SteamError)?.errorDescription ?? "Не получилось: \(error.localizedDescription)")
    }
    private func fail(_ text: String) {
        problem = text
        switch stage {
        case .approving: stage = .signedOut
        case .confirming: stage = .password
        case .working: stage = Vault.session == nil ? .password : .ready
        default: break
        }
    }

    #if DEBUG
    /// Screens for screenshots: FOREST_DEMO=ready|download|paused|installed. Nothing is signed in or downloaded.
    private func demo() -> Bool {
        guard let name = ProcessInfo.processInfo.environment["FOREST_DEMO"] else { return false }
        account = "demo"
        depots = [DepotChoice(depot: GameCatalog.depot, manifest: 0, size: 6_000_000_000, download: 2_100_000_000)]
        let p = DownloadProgress(done: 2_580_000_000, total: 6_000_000_000, bytesPerSecond: 24_000_000)
        switch name {
        case "signedout": account = nil; stage = .signedOut
        case "password": account = nil; stage = .password
        case "confirm": account = nil; stage = .confirming(app: true, code: .appCode)
        case "ready": stage = .ready
        case "download": stage = .downloading(p)
        case "paused": stage = .paused(p)
        case "installed": stage = .installed
        default: return false
        }
        return true
    }
    #endif
}
