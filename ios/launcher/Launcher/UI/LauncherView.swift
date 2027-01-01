import SwiftUI
import CoreImage.CIFilterBuiltins

struct LauncherView: View {
    @Bindable var model: LauncherModel
    @State private var confirmDelete = false
    @State private var settings = GameSettings()
    @State private var showSettings = false
    @State private var login = ""
    @State private var password = ""
    @State private var code = ""
    @FocusState private var focus: Field?
    private enum Field { case login, password, code }

    var body: some View {
        ZStack {
            Palette.night.ignoresSafeArea()
            Contours(fraction: fraction)
                .opacity(isApproving ? 0.35 : 1)
                .animation(.easeOut(duration: 0.4), value: fraction)
            GeometryReader { g in
                ScrollView {
                    VStack(alignment: .leading, spacing: 0) {
                        header
                        Spacer(minLength: 12)
                        content(wide: g.size.width > 600)
                    }
                    .frame(maxWidth: 520, alignment: .leading)
                    .padding(.horizontal, 24)
                    .padding(.vertical, 12)
                    .frame(maxWidth: .infinity, minHeight: g.size.height, alignment: .leading)
                }
                .scrollBounceBehavior(.basedOnSize)
                .scrollDismissesKeyboard(.interactively)
            }
        }
        .sheet(isPresented: $showSettings) { SettingsView(settings: settings).preferredColorScheme(.dark) }
        .onChange(of: model.stage) { password = ""; code = "" }
        .foregroundStyle(Palette.text)
        .tint(Palette.ember)
        .confirmationDialog("Загрузить через мобильный интернет?", isPresented: $model.askMobileData, titleVisibility: .visible) {
            Button("Загрузить") { model.download(mobileDataAllowed: true) }
            Button("Подождать Wi-Fi", role: .cancel) {}
        } message: { Text("Нужно скачать около \(SteamError.size(model.downloadSize)).") }
        .confirmationDialog("Удалить файлы игры?", isPresented: $confirmDelete, titleVisibility: .visible) {
            Button("Удалить", role: .destructive) { model.deleteGame() }
        } message: { Text("Сохранения останутся. Игру можно будет скачать снова.") }
    }

    private var fraction: Double {
        switch model.stage {
        case .downloading(let p), .paused(let p), .checking(let p): p.fraction
        case .installed: 1
        default: 0
        }
    }
    private var isApproving: Bool { 
        switch model.stage { case .approving, .password, .confirming: true; default: false }
    }

    private var header: some View {
        HStack(alignment: .firstTextBaseline) {
            VStack(alignment: .leading, spacing: 2) {
                Text("The Forest").font(.title2.weight(.semibold)).fontWidth(.expanded)
                Text("Неофициальный запуск на iPhone").font(.footnote).foregroundStyle(Palette.quiet)
            }
            Spacer()
            if let account = model.account {
                Menu {
                    Section(account) {
                        if model.stage == .installed {
                            Button("Проверить файлы", systemImage: "checkmark.shield") { model.checkFiles() }
                            Button("Удалить игру", systemImage: "trash", role: .destructive) { confirmDelete = true }
                        }
                        Button("Выйти из Steam", systemImage: "rectangle.portrait.and.arrow.right") { model.signOut() }
                    }
                } label: {
                    Image(systemName: "person.crop.circle").font(.title2).frame(width: 44, height: 44)
                }
                .accessibilityLabel("Аккаунт и файлы")
            }
        }
    }

    @ViewBuilder private func content(wide: Bool) -> some View {
        VStack(alignment: .leading, spacing: 14) {
            switch model.stage {
            case .starting: EmptyView()
            case .signedOut:
                title("Нужна ваша копия игры", "Войдите в аккаунт Steam, на котором куплена The Forest. Вход подтверждается в приложении Steam.")
                note
                main("Войти через Steam") { model.askPassword() }
                Text("Valve не поддерживает загрузку сторонними программами. Этот способ может перестать работать.")
                    .font(.footnote).foregroundStyle(Palette.quiet)
            case .approving(let link):
                approval(link, wide: wide)
            case .password: passwordForm
            case .confirming(let app, let kind): confirmation(app: app, kind: kind)
            case .working(let text):
                HStack(spacing: 12) { ProgressView(); Text(text).font(.headline) }
                    .padding(.bottom, 24)
            case .ready:
                title("Игра ещё не загружена", sizes)
                note
                main("Загрузить игру") { model.download() }
            case .downloading(let p):
                progress(p, "Загрузка", p.bytesPerSecond > 0 ? "\(SteamError.size(Int64(p.bytesPerSecond)))/с\(remaining(p))" : "Готовлю список файлов")
                second("Пауза") { model.pause() }
                Text("Не закрывайте приложение. Если свернуть его, загрузка продолжится, когда вы вернётесь.")
                    .font(.footnote).foregroundStyle(Palette.quiet)
            case .paused(let p):
                progress(p, "Пауза", "Загруженное сохранено")
                note
                main("Продолжить загрузку") { model.download() }
            case .checking(let p):
                progress(p, "Проверка файлов", "")
                second("Остановить") { model.pause() }
            case .installed:
                title("Игра загружена", nil)
                note
                main("Играть") { model.play() }
                second("Настройки игры: \(settings.preset.title)") { showSettings = true }
                if !GameLog.files.isEmpty {
                    ShareLink("Отправить журнал запуска", items: GameLog.files)
                        .font(.subheadline).frame(maxWidth: .infinity, minHeight: 44)
                }
            }
        }
    }

    private var sizes: String {
        model.diskSize > 0
            ? "Скачать нужно \(SteamError.size(model.downloadSize)), на iPhone игра займёт \(SteamError.size(model.diskSize))."
            : "Загрузка пойдёт с серверов Steam."
    }

    @ViewBuilder private var note: some View {
        if let problem = model.problem {
            Text(problem).font(.subheadline).foregroundStyle(Palette.ember).fixedSize(horizontal: false, vertical: true)
        }
    }

    private func title(_ text: String, _ detail: String?) -> some View {
        VStack(alignment: .leading, spacing: 6) {
            Text(text).font(.title.weight(.semibold))
            if let detail { Text(detail).font(.body).foregroundStyle(Palette.quiet).fixedSize(horizontal: false, vertical: true) }
        }
    }

    private func progress(_ p: DownloadProgress, _ name: String, _ detail: String) -> some View {
        VStack(alignment: .leading, spacing: 4) {
            Text(name).font(.headline).foregroundStyle(Palette.quiet)
            Text(p.fraction, format: .percent.precision(.fractionLength(0)))
                .font(.system(size: 76, weight: .semibold)).fontWidth(.expanded).monospacedDigit()
                .contentTransition(.numericText())
            Text("\(SteamError.size(p.done)) из \(SteamError.size(p.total))").font(.body.monospacedDigit())
            if !detail.isEmpty { Text(detail).font(.subheadline.monospacedDigit()).foregroundStyle(Palette.quiet) }
        }
        .accessibilityElement(children: .combine)
    }

    private func remaining(_ p: DownloadProgress) -> String {
        guard p.bytesPerSecond > 1000 else { return "" }
        let minutes = Int((Double(p.total - p.done) / p.bytesPerSecond / 60).rounded(.up))
        return minutes > 90 ? ", ещё около \(Int((Double(minutes) / 60).rounded())) ч" : ", ещё около \(minutes) мин"
    }

    @ViewBuilder private var passwordForm: some View {
        title("Вход в Steam", "Пароль зашифровывается и уходит только в Steam. Лаунчер его не сохраняет: после входа остаётся ключ, который лежит в Связке ключей этого iPhone.")
        field { TextField("Логин Steam", text: $login, prompt: hint("Логин Steam (не почта)")).textContentType(.username).focused($focus, equals: .login).submitLabel(.next).onSubmit { focus = .password } }
        field { SecureField("Пароль", text: $password, prompt: hint("Пароль")).textContentType(.password).focused($focus, equals: .password).submitLabel(.go).onSubmit(sendPassword) }
        note
        main("Войти", action: sendPassword).disabled(login.isEmpty || password.isEmpty).opacity(login.isEmpty || password.isEmpty ? 0.5 : 1)
        HStack(spacing: 12) {
            second("По QR-коду") { model.signInWithCode() }
            second("Отмена") { model.cancelSignIn() }
        }
    }

    private func sendPassword() {
        guard !login.isEmpty, !password.isEmpty else { return }
        focus = nil
        model.signIn(account: login.trimmingCharacters(in: .whitespaces), password: password)
        password = ""
    }

    @ViewBuilder private func confirmation(app: Bool, kind: SteamConnection.Guard?) -> some View {
        if app {
            title("Подтвердите вход", "Откройте приложение Steam на этом iPhone и разрешите вход. Потом вернитесь сюда.")
            note
            main("Открыть Steam") { model.openSteam() }
        } else {
            title(kind == nil ? "Подтвердите вход" : "Введите код", kind == .emailCode ? "Steam отправил код на вашу почту." : kind == .appCode ? "Код есть в приложении Steam, в разделе Steam Guard." : "Steam отправил письмо со ссылкой. Откройте её и вернитесь сюда.")
            note
        }
        if kind != nil {
            HStack(spacing: 12) {
                field {
                    TextField("Код Steam Guard", text: $code, prompt: hint(app ? "Или код Steam Guard" : "Код")).textContentType(.oneTimeCode).focused($focus, equals: .code)
                        .submitLabel(.go).onSubmit { model.send(code: code) }
                }
                second("Готово") { focus = nil; model.send(code: code) }.frame(width: 120).disabled(code.count < 5)
            }
        }
        second("Отмена") { model.cancelSignIn() }
    }

    private func hint(_ text: String) -> Text { Text(text).foregroundStyle(Palette.quiet) }

    private func field(@ViewBuilder _ content: () -> some View) -> some View {
        content().autocorrectionDisabled().textInputAutocapitalization(.never).font(.body)
            .padding(.horizontal, 18).frame(minHeight: 50).background(.white.opacity(0.10), in: .rect(cornerRadius: 16))
    }

    @ViewBuilder private func approval(_ link: URL?, wide: Bool) -> some View {
        if wide { HStack(alignment: .bottom, spacing: 24) { code(link, side: 170); VStack(alignment: .leading, spacing: 12) { approvalText(link) } } }
        else { VStack(alignment: .leading, spacing: 16) { code(link, side: 220).frame(maxWidth: .infinity); approvalText(link) } }
    }

    @ViewBuilder private func approvalText(_ link: URL?) -> some View {
        title("Отсканируйте код", "Сделайте это приложением Steam на другом телефоне. Если Steam только на этом iPhone, войдите по паролю.")
        note
        main("Войти по паролю") { model.cancelSignIn(); model.askPassword() }
        HStack(spacing: 12) {
            second("Открыть Steam") { model.openSteam() }.disabled(link == nil)
            second("Отмена") { model.cancelSignIn() }
        }
    }

    @ViewBuilder private func code(_ link: URL?, side: CGFloat) -> some View {
        ZStack {
            RoundedRectangle(cornerRadius: 20).fill(.white)
            if let link, let image = Self.qr(link) {
                Image(decorative: image, scale: 1).interpolation(.none).resizable().padding(16)
            } else { ProgressView().tint(.black) }
        }
        .frame(width: side, height: side)
        .accessibilityLabel("QR-код для входа в Steam")
    }

    private static func qr(_ link: URL) -> CGImage? {
        let f = CIFilter.qrCodeGenerator()
        f.message = Data(link.absoluteString.utf8); f.correctionLevel = "M"
        return f.outputImage.flatMap { CIContext().createCGImage($0, from: $0.extent) }
    }

    private func main(_ text: String, action: @escaping () -> Void) -> some View {
        Button(action: action) { Text(text).font(.headline).foregroundStyle(Palette.night).frame(maxWidth: .infinity, minHeight: 54).contentShape(.capsule) }
            .background(Palette.ember, in: .capsule)
    }
    private func second(_ text: String, _ action: @escaping () -> Void) -> some View {
        Button(action: action) { Text(text).font(.headline).foregroundStyle(Palette.text).frame(maxWidth: .infinity, minHeight: 50).contentShape(.capsule) }
            .background(.white.opacity(0.12), in: .capsule)
    }
}
