// tests/settings.sh: what the settings screen leaves in UserDefaults for the port.
import Foundation

@main struct SettingsTest {
    @MainActor static func main() {
        let name = "forest-settings-test", store = UserDefaults(suiteName: name)!
        store.removePersistentDomain(forName: name)
        defer { store.removePersistentDomain(forName: name) }
        func saved() -> [Int] { GameSetting.allCases.map { store.object(forKey: $0.rawValue) as? Int ?? -1 } }
        func check(_ ok: Bool, _ what: String) { print(ok ? "ok  " : "FAIL", what); if !ok { exit(1) } }

        check(GameSetting.allCases.map(\.rawValue) == ["gfxLines", "gfxUpscale", "gfxFps", "gfxPace", "gfxShadows", "gfxDistance", "gfxGrass", "gfxTextures", "gfxLight", "gfxEffects", "gfxPhysics"], "key names")
        for p in GamePreset.ready { for s in GameSetting.allCases { check(s.options.contains { $0.value == p.value(s) }, "\(p) \(s) is on the list") } }
        let first = GameSettings(store: store)
        check(first.preset == .balanced && saved() == [540, 1, 60, 1, 1, 0, 1, 1, 2, 1, 0], "first start is balanced")
        first.choose(.fast); check(saved() == [540, 1, 60, 1, 0, 0, 0, 1, 1, 0, 0], "fast")
        first.choose(.quality); check(saved() == [720, 0, 30, 1, 1, 1, 1, 2, 2, 1, 1], "quality")
        first[.fps] = 30; check(first.preset == .quality, "the same value changes nothing")
        first[.fps] = 40; check(first.preset == .quality && saved() == [720, 0, 40, 1, 1, 1, 1, 2, 2, 1, 1], "the limit alone keeps the preset")
        check(GameSettings(store: store)[.fps] == 40, "the player's own limit is kept after a restart")
        first[.grass] = 2; check(store.string(forKey: "gfxPreset") == "custom" && saved() == [720, 0, 40, 1, 1, 1, 2, 2, 2, 1, 1], "a change of the picture makes it custom")
        let second = GameSettings(store: store)
        check(second.preset == .custom && second[.fps] == 40 && second[.lines] == 720 && second[.grass] == 2, "kept after a restart")
        store.set(7, forKey: "gfxShadows"); store.removeObject(forKey: "gfxGrass")
        let third = GameSettings(store: store)
        check(third[.shadows] == 1 && third[.grass] == 1 && third[.fps] == 40, "a wrong or missing value becomes the balanced one")
        third.choose(.fast); store.set(999, forKey: "gfxLines")
        check(GameSettings(store: store)[.lines] == 540, "a ready preset follows the table")

        func old(_ v: [Int]) -> GameSettings {  // as 0.27 left it, before gfxOwn
            store.removeObject(forKey: "gfxOwn"); store.set("custom", forKey: "gfxPreset")
            for (s, v) in zip(GameSetting.allCases, v) { store.set(v, forKey: s.rawValue) }
            return GameSettings(store: store)
        }
        let old29 = old([720, 0, 60, 0, 1, 1, 1, 1, 2, 1, 0])  // from the log of 29 December
        check(old29.preset == .balanced && saved() == [540, 1, 60, 0, 1, 0, 1, 1, 2, 1, 0], "old balanced with its own pace becomes today's, the pace stays")
        check(GameSettings(store: store)[.pace] == 0, "and stays after a restart")
        check(old([540, 2, 120, 0, 0, 0, 0, 1, 1, 0, 0]).preset == .fast && saved()[2] == 120, "the same for fast")
        let mine = [720, 0, 60, 0, 2, 1, 1, 1, 2, 1, 0]
        check(old(mine).preset == .custom && saved() == mine, "a picture of one's own is not touched")
        let again = GameSettings(store: store); again[.shadows] = 1
        check(GameSettings(store: store).preset == .custom && saved()[0] == 720, "chosen by hand later, the old numbers stay")
    }
}
