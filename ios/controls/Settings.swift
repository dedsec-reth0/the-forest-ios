// The controls' own settings and the layout editor.
import UIKit

final class SettingsPanel: UIView {
    private unowned let owner: TouchControls
    private let card = UIView()
    private var actions: [ObjectIdentifier: (UIControl) -> Void] = [:]

    init(_ o: TouchControls) {
        owner = o
        super.init(frame: .zero)
        backgroundColor = UIColor.black.withAlphaComponent(0.45)
        card.backgroundColor = Ink.coal
        card.layer.cornerRadius = 22; card.layer.cornerCurve = .continuous
        card.layer.borderWidth = 1; card.layer.borderColor = Ink.bone.withAlphaComponent(0.18).cgColor
        card.translatesAutoresizingMaskIntoConstraints = false
        addSubview(card)

        let title = UILabel()
        title.text = t("Управление", "Controls"); title.font = .systemFont(ofSize: 22, weight: .bold); title.textColor = Ink.bone
        let done = button(t("Готово", "Done"), filled: true) { [weak self] in self?.removeFromSuperview() }
        let head = UIStackView(arrangedSubviews: [title, UIView(), done])
        head.alignment = .center

        let s = o.settings
        let left = column([
            slider(t("Скорость камеры", "Camera speed"), 0.3, 3, s.sensitivity) { $0.sensitivity = $1 },
            slider(t("Размер кнопок", "Button size"), 0.8, 1.15, s.size) { $0.size = $1 },
            slider(t("Заметность кнопок", "Button visibility"), 0.25, 1, s.opacity) { $0.opacity = $1 },
        ])
        let right = column([
            toggle(t("Подписи под кнопками", "Button captions"), s.labels) { $0.labels = $1 },
            toggle(t("Вибрация при нажатии", "Vibrate on press"), s.haptics) { $0.haptics = $1 },
            toggle(t("Камера вверх-вниз наоборот", "Invert camera up/down"), s.invertY) { $0.invertY = $1 },
            toggle(t("Для левой руки", "Left-handed"), s.leftHanded) { $0.leftHanded = $1 },
            toggle(t("В игре выбран присед по нажатию", "The game's crouch toggle is on"), s.crouchToggleInGame) { $0.crouchToggleInGame = $1 },
        ])
        let cols = UIStackView(arrangedSubviews: [left, right])
        cols.spacing = 36; cols.distribution = .fillEqually; cols.alignment = .top
        let edit = button(t("Переставить кнопки", "Move the buttons"), filled: false) { [weak self] in
            self?.removeFromSuperview(); self?.owner.showEditor()
        }
        let foot = UIStackView(arrangedSubviews: [edit, UIView()])
        let all = UIStackView(arrangedSubviews: [head, cols, foot])
        all.axis = .vertical; all.spacing = 16
        all.translatesAutoresizingMaskIntoConstraints = false
        card.addSubview(all)
        NSLayoutConstraint.activate([
            card.centerXAnchor.constraint(equalTo: safeAreaLayoutGuide.centerXAnchor),
            card.centerYAnchor.constraint(equalTo: safeAreaLayoutGuide.centerYAnchor),
            card.widthAnchor.constraint(lessThanOrEqualToConstant: 740),
            card.widthAnchor.constraint(lessThanOrEqualTo: safeAreaLayoutGuide.widthAnchor, constant: -16),
            card.widthAnchor.constraint(equalToConstant: 740).with(.defaultHigh),
            all.leadingAnchor.constraint(equalTo: card.leadingAnchor, constant: 26),
            all.trailingAnchor.constraint(equalTo: card.trailingAnchor, constant: -26),
            all.topAnchor.constraint(equalTo: card.topAnchor, constant: 18),
            all.bottomAnchor.constraint(equalTo: card.bottomAnchor, constant: -18),
        ])
    }
    required init?(coder: NSCoder) { fatalError() }

    private func column(_ v: [UIView]) -> UIStackView { let s = UIStackView(arrangedSubviews: v); s.axis = .vertical; s.spacing = 12; return s }
    private func label(_ s: String) -> UILabel {
        let l = UILabel(); l.text = s; l.font = .systemFont(ofSize: 15); l.textColor = Ink.bone; l.numberOfLines = 2; return l
    }
    private func button(_ s: String, filled: Bool, _ f: @escaping () -> Void) -> UIButton {
        var c = filled ? UIButton.Configuration.filled() : .bordered()
        c.title = s; c.cornerStyle = .capsule
        c.baseBackgroundColor = filled ? Ink.ember : Ink.bone.withAlphaComponent(0.12)
        c.baseForegroundColor = filled ? Ink.coal : Ink.bone
        return UIButton(configuration: c, primaryAction: UIAction { _ in f() })
    }
    private func slider(_ name: String, _ lo: Float, _ hi: Float, _ v: CGFloat, _ f: @escaping (inout ControlSettings, CGFloat) -> Void) -> UIView {
        let l = label(name), n = label(""), s = UISlider()
        n.font = .monospacedDigitSystemFont(ofSize: 15, weight: .regular); n.textColor = Ink.bone.withAlphaComponent(0.6)
        let show = { (x: Float) in n.text = "\(Int((x * 100).rounded())) %" }
        s.minimumValue = lo; s.maximumValue = hi; s.value = Float(v); s.minimumTrackTintColor = Ink.ember
        s.accessibilityLabel = name
        show(s.value)
        s.addAction(UIAction { [weak self, weak s] _ in
            guard let self, let s else { return }
            show(s.value); f(&self.owner.settings, CGFloat(s.value))
        }, for: .valueChanged)
        let top = UIStackView(arrangedSubviews: [l, UIView(), n])
        let c = UIStackView(arrangedSubviews: [top, s]); c.axis = .vertical; c.spacing = 4
        return c
    }
    private func toggle(_ name: String, _ v: Bool, _ f: @escaping (inout ControlSettings, Bool) -> Void) -> UIView {
        let s = UISwitch(); s.isOn = v; s.onTintColor = Ink.ember; s.accessibilityLabel = name
        s.addAction(UIAction { [weak self, weak s] _ in guard let self, let s else { return }; f(&self.owner.settings, s.isOn) }, for: .valueChanged)
        s.setContentHuggingPriority(.required, for: .horizontal); s.setContentCompressionResistancePriority(.required, for: .horizontal)
        let c = UIStackView(arrangedSubviews: [label(name), s]); c.alignment = .center; c.spacing = 12
        return c
    }
}

extension NSLayoutConstraint { func with(_ p: UILayoutPriority) -> Self { priority = p; return self } }

/// Drag a control to move it; the bar changes the size of the chosen one or hides it. Edits the screen the game is on.
final class LayoutEditor: UIView {
    private unowned let owner: TouchControls
    private var views: [ControlID: ControlButton] = [:]
    private var chosen: ControlID?
    private var grab = CGPoint.zero
    private let bar = UIStackView(), name = UILabel(), size = UISlider()
    private lazy var hide = UIButton(configuration: .plain(), primaryAction: UIAction { [weak self] _ in self?.toggleHidden() })

    init(_ o: TouchControls) {
        owner = o
        super.init(frame: .zero)
        backgroundColor = UIColor.black.withAlphaComponent(0.5)
        for s in controlSpecs where o.visible(s, editing: true) && s.id != .pointer {
            let b = ControlButton(s.id); views[s.id] = b; addSubview(b)
        }
        name.textColor = Ink.bone; name.font = .systemFont(ofSize: 15, weight: .semibold); name.textAlignment = .center
        size.minimumValue = 0.7; size.maximumValue = 1.6; size.minimumTrackTintColor = Ink.ember
        size.accessibilityLabel = t("Размер кнопки", "Button size")
        size.addAction(UIAction { [weak self] _ in self?.edit { $0.scale = CGFloat(self?.size.value ?? 1) } }, for: .valueChanged)
        let reset = plain(t("Сбросить всё", "Reset all")) { [weak self] in self?.owner.settings.overrides = [:]; self?.choose(nil) }
        let done = plain(t("Готово", "Done")) { [weak self] in self?.close() }
        done.configuration?.baseForegroundColor = Ink.ember
        for v in [hide, size, reset, done] { bar.addArrangedSubview(v) }
        bar.spacing = 6; bar.alignment = .center
        bar.isLayoutMarginsRelativeArrangement = true; bar.directionalLayoutMargins = .init(top: 4, leading: 8, bottom: 4, trailing: 8)
        bar.backgroundColor = Ink.coal.withAlphaComponent(0.96); bar.layer.cornerRadius = 24
        hide.configuration?.baseForegroundColor = Ink.bone
        for v in [bar, name] { v.translatesAutoresizingMaskIntoConstraints = false; addSubview(v) }
        NSLayoutConstraint.activate([
            bar.centerXAnchor.constraint(equalTo: safeAreaLayoutGuide.centerXAnchor, constant: -92),
            bar.centerYAnchor.constraint(equalTo: safeAreaLayoutGuide.centerYAnchor, constant: -10),
            size.widthAnchor.constraint(equalToConstant: 110), bar.heightAnchor.constraint(equalToConstant: 48),
            name.centerXAnchor.constraint(equalTo: bar.centerXAnchor), name.bottomAnchor.constraint(equalTo: bar.topAnchor, constant: -8),
        ])
        owner.hideForEditor(true)
        choose(nil)
    }
    required init?(coder: NSCoder) { fatalError() }

    private func plain(_ s: String, _ f: @escaping () -> Void) -> UIButton {
        var c = UIButton.Configuration.plain(); c.title = s; c.baseForegroundColor = Ink.bone
        return UIButton(configuration: c, primaryAction: UIAction { _ in f() })
    }
    private func close() { owner.hideForEditor(false); owner.setNeedsLayout(); removeFromSuperview() }
    private func over(_ id: ControlID) -> ControlSettings.Override { owner.settings.overrides[id.rawValue] ?? .init() }
    private func edit(_ f: (inout ControlSettings.Override) -> Void) {
        guard let id = chosen else { return }
        var o = over(id); f(&o)
        owner.settings.overrides[id.rawValue] = o
        refresh()
    }
    private func toggleHidden() { edit { $0.hidden.toggle() } }
    func choose(_ id: ControlID?) { chosen = id; refresh() }
    private func refresh() {
        let s = chosen.flatMap { specByID[$0] }
        name.text = s.map { t($0.ru, $0.en) } ?? t("Перетащите кнопку или выберите её", "Drag a button or tap it")
        size.isEnabled = s != nil; size.value = Float(chosen.map { over($0).scale } ?? 1)
        hide.isEnabled = chosen.map { !unhideable.contains($0) } ?? false
        hide.configuration?.title = chosen.map { over($0).hidden } == true ? t("Показать", "Show") : t("Скрыть", "Hide")
        setNeedsLayout()
    }
    override func layoutSubviews() {
        super.layoutSubviews()
        for (id, v) in views {
            v.layout(place(specByID[id]!, in: owner.safe, owner.settings), labels: owner.settings.labels)
            v.lit = id == chosen
            v.alpha = over(id).hidden ? 0.3 : 1
        }
    }
    override func touchesBegan(_ ts: Set<UITouch>, with e: UIEvent?) {
        guard let p = ts.first?.location(in: self) else { return }
        let id = hit(p, views.keys.map { place(specByID[$0]!, in: owner.safe, owner.settings) })
        if let id { let c = views[id]!.center; grab = .init(x: c.x - p.x, y: c.y - p.y) }
        choose(id)
    }
    override func touchesMoved(_ ts: Set<UITouch>, with e: UIEvent?) {
        guard let p = ts.first?.location(in: self), let id = chosen else { return }
        // The offset is measured from where the control would stand without one.
        var plain = owner.settings; var o = over(id); o.dx = 0; o.dy = 0; plain.overrides[id.rawValue] = o
        let home = place(specByID[id]!, in: owner.safe, plain)
        let r = home.radius, s = owner.safe
        let x = min(max(p.x + grab.x, s.minX + r), s.maxX - r), y = min(max(p.y + grab.y, s.minY + r), s.maxY - r)
        edit { $0.dx = x - home.center.x; $0.dy = y - home.center.y }
    }
}
