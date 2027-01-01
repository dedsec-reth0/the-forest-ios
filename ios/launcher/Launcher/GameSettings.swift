// What the player sets up before the game starts. The whole list, its values and the presets are in this file and nowhere else.
//
// The values are Int in UserDefaults.standard, like "wholeScreen" and "statistics". The port reads them when the game starts;
// a missing key means the balanced value there too. "gfxPreset" is for the launcher only.
import Foundation
import Observation

enum GamePreset: String, CaseIterable {
    case fast, balanced, quality, custom

    static let ready: [GamePreset] = [.fast, .balanced, .quality]

    var title: String {
        switch self { case .fast: "Быстро"; case .balanced: "Баланс"; case .quality: "Красиво"; case .custom: "Своё" }
    }
    var detail: String {
        switch self {
        case .fast: "Всё ради FPS: меньше травы и эффектов. До 60 кадров. Чёткость добавляет MetalFX, пока телефон успевает."
        case .balanced: "Как «Быстро», но больше травы и теней, полные лучи света и свечение. До 60 кадров."
        case .quality: "Чётче без MetalFX, кусты видны дальше, точная физика. Ровные 30 кадров. Предел можно поднять ниже."
        case .custom: "Настройки изменены вручную."
        }
    }
    /// In the order of GameSetting.allCases.
    fileprivate var values: [Int] {
        switch self { //          lines upscale fps pace shadows distance grass textures light effects physics
        case .fast:              [540,  1,      60, 1,   0,      0,       0,    1,       1,    0,      0]
        case .balanced, .custom: [540,  1,      60, 1,   1,      0,       1,    1,       2,    1,      0]
        case .quality:           [720,  0,      30, 1,   1,      1,       1,    2,       2,    1,      1]
        }
    }
    func value(_ setting: GameSetting) -> Int { values[GameSetting.allCases.firstIndex(of: setting)!] }
}

enum GameSetting: String, CaseIterable, Identifiable {
    case lines = "gfxLines", upscale = "gfxUpscale", fps = "gfxFps", pace = "gfxPace", shadows = "gfxShadows", distance = "gfxDistance"
    case grass = "gfxGrass", textures = "gfxTextures", light = "gfxLight", effects = "gfxEffects", physics = "gfxPhysics"

    var id: String { rawValue }

    var title: String {
        switch self {
        case .lines: "Чёткость картинки"
        case .upscale: "Умное увеличение (MetalFX)"
        case .fps: "Предел кадров в секунду"
        case .pace: "Если телефон не успевает"
        case .shadows: "Тени"
        case .distance: "Дальность кустов и мелочей"
        case .grass: "Трава"
        case .textures: "Текстуры"
        case .light: "Свет в лесу"
        case .effects: "Эффекты"
        case .physics: "Физика"
        }
    }
    var detail: String? {
        switch self {
        case .lines: "Высота картинки в точках. Она растягивается на экран. Чем меньше, тем быстрее и мягче."
        case .upscale: "Собирает чёткую картинку из нескольких кадров, как DLSS: края гладкие, надписи крупные. «Экономно» нагружает телефон почти как без него, «Красиво» сильнее. Если из-за него падает FPS, игра сама его выключит. Когда оно выключено, края всё равно сглаживаются."
        case .fps: "Чаще этого игра рисовать не будет. На 30 телефон меньше греется."
        case .pace: "Ровно: игра сама держит 60, 40 или 30, картинка без рывков, горячий телефон остывает. Максимум: столько кадров, сколько выходит, даже на горячем телефоне. Возможны рывки, телефон греется сильнее."
        case .textures: "Полные занимают примерно на 660 МБ памяти больше."
        case .effects: "Свечение, мягкие тени в углах, зерно, размытие в движении."
        case .physics: "Сколько раз в секунду считается движение предметов. 30 разгружает процессор, ходьба остаётся плавной."
        default: nil
        }
    }
    var options: [(value: Int, name: String)] {
        switch self {
        case .lines: [450, 540, 630, 720, 900, 1080].map { ($0, "\($0)") }
        case .upscale: [(0, "Выключено"), (1, "Экономно"), (2, "Красиво")]
        case .fps: [30, 40, 60, 120].map { ($0, "\($0)") }
        case .pace: [(1, "Ровно"), (0, "Максимум")]
        case .shadows: [(0, "Минимум"), (1, "Низкие"), (2, "Средние"), (3, "Высокие")]
        case .distance: [(0, "Близко"), (1, "Обычная"), (2, "Далеко"), (3, "Очень далеко")]
        case .grass: [(0, "Мало"), (1, "Обычная"), (2, "Густая")]
        case .textures: [(0, "Низкие"), (1, "Средние"), (2, "Полные")]
        case .light: [(0, "Простой"), (1, "Лучи, слабые"), (2, "Лучи, полные")]
        case .effects: [(0, "Выключены"), (1, "Основные"), (2, "Все")]
        case .physics: [(0, "30"), (1, "60")]
        }
    }
}

@MainActor @Observable final class GameSettings {
    private(set) var preset: GamePreset
    private var values: [GameSetting: Int] = [:]
    @ObservationIgnored private let store: UserDefaults

    /// How the game runs, not how it looks: changing these leaves the preset chosen, so that its picture keeps following the table.
    private static let running: [GameSetting] = [.fps, .pace]
    /// Those of them the player set by hand; the rest follow the table too.
    private var own: Set<GameSetting> = []

    init(store: UserDefaults = .standard) {
        self.store = store
        var preset = store.string(forKey: "gfxPreset").flatMap(GamePreset.init) ?? .balanced
        func saved(_ s: GameSetting) -> Int? {
            (store.object(forKey: s.rawValue) as? Int).flatMap { v in s.options.contains { $0.value == v } ? v : nil }
        }
        var own = Set((store.stringArray(forKey: "gfxOwn") ?? []).compactMap(GameSetting.init))
        if store.stringArray(forKey: "gfxOwn") == nil, preset == .custom {
            // Up to 0.27 any change, also of the pace alone, made it "custom" for good, with the numbers of that day.
            let picture = GameSetting.allCases.filter { !Self.running.contains($0) }, was = picture.map { saved($0) ?? -1 }
            if was == [720, 0, 1, 1, 1, 1, 2, 1, 0] { preset = .balanced }  // "balanced" of 0.25
            else if was == [540, 2, 1, 0, 1, 1, 2, 1, 0] { preset = .balanced }  // MetalFX until 0.35
            else if was == [540, 2, 0, 0, 0, 1, 1, 0, 0] { preset = .fast }
            else if let same = GamePreset.ready.first(where: { p in was == picture.map(p.value) }) { preset = same }
            if preset != .custom { own = Set(Self.running.filter { s in saved(s).map { $0 != preset.value(s) } ?? false }) }
        }
        self.preset = preset
        self.own = own
        // A ready preset always means today's table, also after an update that changed its numbers.
        for s in GameSetting.allCases { values[s] = (preset == .custom || own.contains(s) ? saved(s) : nil) ?? preset.value(s) }
        save()
    }

    subscript(_ setting: GameSetting) -> Int {
        get { values[setting] ?? GamePreset.balanced.value(setting) }
        set {
            guard newValue != self[setting] else { return }
            values[setting] = newValue
            if Self.running.contains(setting) { own.insert(setting) } else { preset = .custom }
            save()
        }
    }

    func choose(_ new: GamePreset) {
        preset = new
        own = []
        for s in GameSetting.allCases { values[s] = new.value(s) }
        save()
    }

    private func save() {
        store.set(preset.rawValue, forKey: "gfxPreset")
        store.set(own.map(\.rawValue).sorted(), forKey: "gfxOwn")
        for (s, v) in values { store.set(v, forKey: s.rawValue) }
    }
}
