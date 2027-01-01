// The game's settings before the start. What is on the list: GameSettings.swift.
import SwiftUI

struct SettingsView: View {
    @Bindable var settings: GameSettings
    @AppStorage("wholeScreen") private var wholeScreen = false  // read by the port (src/host/ios_app.mm)
    @AppStorage("statistics") private var statistics = true     // the same
    @Environment(\.dismiss) private var dismiss

    var body: some View {
        VStack(spacing: 0) {
            HStack {
                Text("Настройки игры").font(.title2.weight(.semibold))
                Spacer()
                Button { dismiss() } label: { Text("Готово").font(.headline).foregroundStyle(Palette.ember).frame(minWidth: 44, minHeight: 44).contentShape(.rect) }
            }
            .padding(.horizontal, 24).padding(.top, 12).padding(.bottom, 4)
            .frame(maxWidth: 640)
            ScrollView {
                VStack(alignment: .leading, spacing: 24) {
                    VStack(spacing: 8) { ForEach(GamePreset.ready, id: \.self, content: preset) }
                    VStack(spacing: 0) {
                        if settings.preset == .custom {
                            Text("Своё: настройки изменены вручную.").font(.footnote).foregroundStyle(Palette.ember)
                                .frame(maxWidth: .infinity, alignment: .leading).padding(.bottom, 6)
                        }
                        ForEach(GameSetting.allCases) { s in
                            row(s)
                            Divider().overlay(Palette.line)
                        }
                        toggle($wholeScreen, "Картинка на весь экран", "Если выключено, игра не заходит под Dynamic Island.")
                        Divider().overlay(Palette.line)
                        toggle($statistics, "Статистика в игре", "FPS, память, нагрев и батарея сбоку от картинки.")
                    }
                    Text("Выбор сохраняется и применяется при запуске. Он заменяет то, что вы меняли в меню Options внутри игры. С настройкой «Ровно» на горячем телефоне предел кадров на время станет ниже.")
                        .font(.footnote).foregroundStyle(Palette.quiet)
                }
                .padding(.horizontal, 24).padding(.top, 8).padding(.bottom, 24)
                .frame(maxWidth: 640)
                .frame(maxWidth: .infinity)
            }
        }
        .background(Palette.night.ignoresSafeArea())
        .foregroundStyle(Palette.text)
        .tint(Palette.ember)
    }

    private func preset(_ p: GamePreset) -> some View {
        let chosen = settings.preset == p
        return Button { settings.choose(p) } label: {
            HStack(spacing: 12) {
                VStack(alignment: .leading, spacing: 2) {
                    Text(p.title).font(.headline)
                    Text(p.detail).font(.footnote).foregroundStyle(Palette.quiet).multilineTextAlignment(.leading)
                }
                Spacer(minLength: 0)
                Image(systemName: chosen ? "checkmark.circle.fill" : "circle").font(.title3).foregroundStyle(chosen ? Palette.ember : Palette.quiet)
            }
            .foregroundStyle(Palette.text)
            .padding(.horizontal, 16).padding(.vertical, 12)
            .background(.white.opacity(chosen ? 0.14 : 0.06), in: .rect(cornerRadius: 16))
            .contentShape(.rect(cornerRadius: 16))
        }
        .buttonStyle(.plain)
        .accessibilityAddTraits(chosen ? .isSelected : [])
    }

    private func row(_ s: GameSetting) -> some View {
        let name = s.options.first { $0.value == settings[s] }?.name ?? ""
        return HStack(spacing: 12) {
            label(s.title, s.detail)
            Spacer(minLength: 0)
            Menu {
                Picker(s.title, selection: $settings[s]) { ForEach(s.options, id: \.value) { Text($0.name).tag($0.value) } }
            } label: {
                HStack(spacing: 6) { Text(name).font(.subheadline.weight(.medium)); Image(systemName: "chevron.up.chevron.down").font(.caption2) }
                    .foregroundStyle(Palette.ember).frame(minHeight: 44).contentShape(.rect)
            }
            .fixedSize()
            .accessibilityLabel(s.title).accessibilityValue(name)
        }
        .padding(.vertical, 6)
    }

    private func toggle(_ on: Binding<Bool>, _ title: String, _ detail: String) -> some View {
        Toggle(isOn: on) { label(title, detail) }.padding(.vertical, 10)
    }

    private func label(_ title: String, _ detail: String?) -> some View {
        VStack(alignment: .leading, spacing: 2) {
            Text(title).font(.subheadline)
            if let detail { Text(detail).font(.footnote).foregroundStyle(Palette.quiet).fixedSize(horizontal: false, vertical: true) }
        }
    }
}
