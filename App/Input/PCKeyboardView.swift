import UIKit

/// The full on-screen PC keyboard: real key down / up through the hub (source pcKeyboard),
/// several fingers at once, modifiers held with one finger or latched with a tap (a latched
/// modifier stays down until the next key is released). Two pages: the main block, and
/// navigation + numeric keypad. Hiding it releases everything it held.
final class PCKeyboardView: UIView {
    var onClose: (() -> Void)?
    private var page = 0
    private var keyViews: [KeyCapView] = []
    private let bar = UIStackView()
    private let pageControl = UISegmentedControl(items: ["Keys", "Nav + Numpad"])
    private var latched = Set<PCKey>()
    private var usedWhileHeld = Set<PCKey>()   // modifiers that had another key pressed meanwhile
    private let hub = InputSystem.shared.hub
    private let source = InputSource.pcKeyboard

    // nil = gap; width in key units
    private typealias Row = [(String?, Double)]
    private static let main: [Row] = [
        [("Escape", 1.2), (nil, 0.3)] + (1...12).map { ("F\($0)", 1.0) } + [(nil, 0.3), ("Delete", 1.2)],
        [("Grave", 1)] + (1...9).map { ("D\($0)", 1.0) } + [("D0", 1), ("Minus", 1), ("Equals", 1), ("Backspace", 2)],
        [("Tab", 1.5)] + "QWERTYUIOP".map { (String($0), 1.0) } + [("LeftBracket", 1), ("RightBracket", 1), ("Backslash", 1.5)],
        [("CapsLock", 1.75)] + "ASDFGHJKL".map { (String($0), 1.0) } + [("Semicolon", 1), ("Quote", 1), ("Enter", 2.25)],
        [("LeftShift", 2.25)] + "ZXCVBNM".map { (String($0), 1.0) } + [("Comma", 1), ("Period", 1), ("Slash", 1), ("RightShift", 1.75), ("Up", 1)],
        [("LeftCtrl", 1.3), ("LeftWin", 1.2), ("LeftAlt", 1.2), ("Space", 5.2), ("RightAlt", 1.2), ("RightCtrl", 1.3),
         ("Left", 1), ("Down", 1), ("Right", 1)],
    ]
    private static let nav: [Row] = [
        [("PrintScreen", 1), ("ScrollLock", 1), ("Menu", 1), (nil, 0.5), ("NumLock", 1), ("NumpadDivide", 1), ("NumpadMultiply", 1), ("NumpadSubtract", 1)],
        [("Insert", 1), ("Home", 1), ("PageUp", 1), (nil, 0.5), ("Numpad7", 1), ("Numpad8", 1), ("Numpad9", 1), ("NumpadAdd", 1)],
        [("Delete", 1), ("End", 1), ("PageDown", 1), (nil, 0.5), ("Numpad4", 1), ("Numpad5", 1), ("Numpad6", 1), ("NumpadEnter", 1)],
        [(nil, 1), ("Up", 1), (nil, 1), (nil, 0.5), ("Numpad1", 1), ("Numpad2", 1), ("Numpad3", 1), ("NumpadDecimal", 1)],
        [("Left", 1), ("Down", 1), ("Right", 1), (nil, 0.5), ("Numpad0", 2), ("LeftShift", 1), ("LeftCtrl", 1)],
        [("F11", 1), ("F12", 1), ("Escape", 1), (nil, 0.5), ("Tab", 1), ("Space", 2), ("Enter", 1)],
    ]

    private static let shortLabels = ["RightShift": "Shift", "RightAlt": "Alt", "RightCtrl": "Ctrl", "CapsLock": "Caps",
                                      "Backspace": "⌫", "PrintScreen": "PrtSc", "ScrollLock": "ScrLk", "NumLock": "Num",
                                      "NumpadDivide": "/", "NumpadMultiply": "*", "NumpadSubtract": "−", "NumpadAdd": "+",
                                      "NumpadEnter": "Enter", "NumpadDecimal": ".", "Numpad0": "0", "Numpad1": "1", "Numpad2": "2", "Numpad3": "3",
                                      "Numpad4": "4", "Numpad5": "5", "Numpad6": "6", "Numpad7": "7", "Numpad8": "8", "Numpad9": "9", "PageUp": "PgUp", "PageDown": "PgDn",
                                      "Insert": "Ins", "Delete": "Del"]

    init() {
        super.init(frame: .zero)
        isMultipleTouchEnabled = true
        backgroundColor = UIColor(white: 0.08, alpha: InputSystem.shared.settings.onScreenKeyboardOpacity)
        layer.cornerRadius = 14
        layer.maskedCorners = [.layerMinXMinYCorner, .layerMaxXMinYCorner]

        pageControl.selectedSegmentIndex = 0
        pageControl.addAction(UIAction { [weak self] _ in self?.showPage(self?.pageControl.selectedSegmentIndex ?? 0) }, for: .valueChanged)
        var close = UIButton.Configuration.plain()
        close.image = UIImage(systemName: "keyboard.chevron.compact.down")
        close.baseForegroundColor = .white
        let closeButton = UIButton(configuration: close, primaryAction: UIAction { [weak self] _ in self?.onClose?() })
        closeButton.accessibilityLabel = "Hide PC keyboard"
        bar.axis = .horizontal
        bar.spacing = 8
        bar.addArrangedSubview(pageControl)
        bar.addArrangedSubview(UIView())
        bar.addArrangedSubview(closeButton)
        addSubview(bar)
        overrideUserInterfaceStyle = .dark
        showPage(0)
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    private func showPage(_ p: Int) {
        page = p
        for v in keyViews { v.removeFromSuperview() }
        keyViews = []
        for row in p == 0 ? Self.main : Self.nav {
            for (id, _) in row {
                guard let id, let info = PCKeyTable.byID[id] else { continue }
                let v = KeyCapView(key: PCKey(id), label: Self.shortLabels[id] ?? info.label, modifier: info.isModifier)
                v.onDown = { [weak self] k in self?.down(k) }
                v.onUp = { [weak self] k in self?.up(k) }
                addSubview(v)
                keyViews.append(v)
            }
        }
        refreshLatches()
        setNeedsLayout()
    }

    override func layoutSubviews() {
        super.layoutSubviews()
        let inset = safeAreaInsets
        let barHeight: CGFloat = 34
        bar.frame = CGRect(x: 8 + inset.left, y: 4, width: bounds.width - 16 - inset.left - inset.right, height: barHeight)
        let rows = page == 0 ? Self.main : Self.nav
        let top = barHeight + 8, gap: CGFloat = 4
        let area = CGRect(x: 4 + inset.left, y: top, width: bounds.width - 8 - inset.left - inset.right,
                          height: bounds.height - top - max(inset.bottom, 4))
        let rowHeight = (area.height - gap * CGFloat(rows.count - 1)) / CGFloat(rows.count)
        var i = 0
        for (r, row) in rows.enumerated() {
            let units = row.reduce(0) { $0 + $1.1 }
            let unit = (area.width - gap * CGFloat(row.count - 1)) / units
            var x = area.minX
            let y = area.minY + CGFloat(r) * (rowHeight + gap)
            for (id, w) in row {
                let width = unit * w
                if let id, PCKeyTable.byID[id] != nil {
                    keyViews[i].frame = CGRect(x: x, y: y, width: width, height: rowHeight)
                    i += 1
                }
                x += width + gap
            }
        }
    }

    // MARK: keys

    private func down(_ k: PCKey) {
        let modifier = k.info?.isModifier == true
        if modifier, latched.contains(k) {
            // tap on a latched modifier: let it go
            latched.remove(k)
            hub.release(k, source: source)
            refreshLatches()
            return
        }
        hub.press(k, source: source)
        if modifier { usedWhileHeld.remove(k) } else { for m in heldModifiers() { usedWhileHeld.insert(m) } }
    }

    private func up(_ k: PCKey) {
        let modifier = k.info?.isModifier == true
        if modifier {
            if !usedWhileHeld.contains(k), !latched.contains(k), keyViews.first(where: { $0.key == k })?.wasShortTap == true {
                latched.insert(k)                    // a tap: stays down for the next key
                refreshLatches()
                return
            }
            hub.release(k, source: source)
            return
        }
        hub.release(k, source: source)
        // a latched modifier is used up by the key it applied to
        if !latched.isEmpty {
            for m in latched { hub.release(m, source: source) }
            latched.removeAll()
            refreshLatches()
        }
    }

    private func heldModifiers() -> [PCKey] {
        keyViews.filter { $0.isModifier && $0.isTouched }.map(\.key) + Array(latched)
    }

    private func refreshLatches() { for v in keyViews { v.latched = latched.contains(v.key) } }

    /// Hidden: nothing it held stays down.
    func releaseAll() {
        latched.removeAll()
        hub.releaseAll(source)
    }
}

/// One key: several touches may hold it (the hub counts the presses).
final class KeyCapView: UIView {
    let key: PCKey
    let isModifier: Bool
    var onDown: ((PCKey) -> Void)?
    var onUp: ((PCKey) -> Void)?
    private let label = UILabel()
    private var touches = Set<UITouch>()
    private var began = 0.0
    private(set) var wasShortTap = false
    var latched = false { didSet { refresh() } }
    var isTouched: Bool { !touches.isEmpty }

    init(key: PCKey, label text: String, modifier: Bool) {
        self.key = key
        isModifier = modifier
        super.init(frame: .zero)
        isMultipleTouchEnabled = true
        layer.cornerRadius = 6
        label.text = text
        label.textColor = .white
        label.textAlignment = .center
        label.font = .systemFont(ofSize: 15, weight: .medium)
        label.adjustsFontSizeToFitWidth = true
        label.minimumScaleFactor = 0.45
        addSubview(label)
        isAccessibilityElement = true
        accessibilityLabel = text
        accessibilityTraits = .keyboardKey
        refresh()
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    override func layoutSubviews() {
        super.layoutSubviews()
        label.frame = bounds.insetBy(dx: 2, dy: 2)
    }

    private func refresh() {
        let down = !touches.isEmpty
        backgroundColor = latched ? .tintColor : down ? UIColor(white: 0.55, alpha: 1)
            : isModifier ? UIColor(white: 0.22, alpha: 1) : UIColor(white: 0.30, alpha: 1)
    }

    override func touchesBegan(_ t: Set<UITouch>, with event: UIEvent?) {
        for _ in t {
            began = CACurrentMediaTime()
            onDown?(key)
        }
        touches.formUnion(t)
        refresh()
    }

    private func end(_ t: Set<UITouch>) {
        let mine = touches.intersection(t)
        touches.subtract(mine)
        wasShortTap = CACurrentMediaTime() - began < 0.3
        for _ in mine { onUp?(key) }
        refresh()
    }

    override func touchesEnded(_ t: Set<UITouch>, with event: UIEvent?) { end(t) }
    override func touchesCancelled(_ t: Set<UITouch>, with event: UIEvent?) { end(t) }
}
