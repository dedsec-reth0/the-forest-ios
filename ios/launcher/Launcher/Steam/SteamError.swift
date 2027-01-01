import Foundation

/// Everything the launcher tells the person when Steam says no. Never holds a token or an account name.
enum SteamError: LocalizedError, Equatable {
    case badData, noConnection, timedOut, notOwned, signInExpired, wrongPassword, wrongCode, noWindowsDepot, unsafePath
    case notEnoughSpace(need: Int64, free: Int64)
    case steam(Int)     // EResult
    case http(Int)

    var errorDescription: String? {
        switch self {
        case .badData: "Steam прислал данные, которые не удалось прочитать. Попробуйте ещё раз."
        case .noConnection: "Нет связи со Steam. Проверьте интернет и попробуйте ещё раз."
        case .timedOut: "Steam не ответил вовремя. Попробуйте ещё раз."
        case .notOwned: "Steam сообщил, что на этом аккаунте нет The Forest. Войдите в аккаунт, на котором куплена игра."
        case .signInExpired: "Вход в Steam устарел. Войдите ещё раз."
        case .wrongPassword: "Steam не принял логин или пароль. Проверьте их и попробуйте ещё раз."
        case .wrongCode: "Steam не принял код. Введите новый."
        case .noWindowsDepot: "Steam не показал файлы Windows-версии. Возможно, игра в магазине изменилась."
        case .unsafePath: "В списке файлов есть недопустимый путь. Загрузка остановлена."
        case .notEnoughSpace(let need, let free):
            "Не хватает места: нужно ещё \(Self.size(need)), свободно \(Self.size(free))."
        case .steam(84): "Steam просит подождать: было слишком много попыток входа. Попробуйте позже."
        case .steam(let code): "Steam отклонил запрос (код \(code))."
        case .http(let code): "Сервер загрузки ответил ошибкой \(code)."
        }
    }
    static func size(_ bytes: Int64) -> String {
        let f = ByteCountFormatter(); f.countStyle = .file
        return f.string(fromByteCount: bytes)
    }
}
