import UIKit

/// The on-screen keyboard of the Windows desktop. An addition to the desktop view's input,
/// not a part of it: the desktop view stays the first responder (touches, hardware keys)
/// until the keyboard button of the session capsule is tapped. Then a hidden text-input
/// view takes over as first responder, which is what makes iOS show its keyboard, with a bar
/// of PC keys above it. What is typed goes through KeyboardTranslator (Models/
/// KeyboardInput.swift) to the Wine driver.
@MainActor
final class DesktopKeyboard {
    private weak var desktop: WineDesktopUIView?
    private let proxy = KeyboardProxyView()
    private let bar = KeyboardAccessoryBar()
    private var translator = KeyboardTranslator()

    /// Called when the keyboard's responder gains or loses the focus.
    var onVisibilityChange: ((Bool) -> Void)?

    var isShown: Bool { proxy.isFirstResponder }

    init() {
        proxy.accessory = bar
        proxy.onInsert = { [weak self] text in self?.insertText(text) }
        proxy.onDelete = { [weak self] in self?.deleteBackward() }
        proxy.onFocusChange = { [weak self] focused in
            guard let self else { return }
            if !focused { self.disarm() }
            self.onVisibilityChange?(focused)
        }
        bar.onSpecial = { [weak self] key in self?.press(key) }
        bar.onModifier = { [weak self] modifier in self?.toggle(modifier) }
        bar.onHide = { [weak self] in self?.hide() }
    }

    func attach(to view: WineDesktopUIView) {
        desktop = view
        proxy.frame = CGRect(x: 0, y: 0, width: 1, height: 1)
        view.addSubview(proxy)
    }

    // MARK: showing

    func show() {
        guard desktop?.window != nil, !isShown else { return }
        let ok = proxy.becomeFirstResponder()
        DiagnosticReport.log("desktop: keyboard show -> \(ok ? "shown" : "REFUSED")")
    }

    func hide() {
        guard isShown else { return }
        proxy.resignFirstResponder()
        desktop?.becomeFirstResponder()      // hardware keys go to the desktop view again
        DiagnosticReport.log("desktop: keyboard hidden")
    }

    func toggle() { if isShown { hide() } else { show() } }

    /// The desktop view joined or left a window (the cover was closed or reopened): leaving
    /// takes the focus away without a word.
    func syncVisibility() {
        if !isShown { disarm() }
        onVisibilityChange?(isShown)
    }

    // MARK: input (the software keyboard, the accessory bar and the debug arguments end here)

    func insertText(_ text: String) {
        send(translator.insert(text))
        bar.update(translator.latch)
    }

    func deleteBackward() {
        send(translator.deleteBackward())
        bar.update(translator.latch)
    }

    func press(_ key: SpecialKey) {
        send(translator.special(key))
        bar.update(translator.latch)
    }

    func toggle(_ modifier: KeyModifier) {
        translator.toggle(modifier)
        bar.update(translator.latch)
    }

    /// -wine-chord: the taps a person would make on the bar and the keyboard.
    func perform(_ chord: ChordCommand) {
        disarm()
        for modifier in chord.modifiers { toggle(modifier) }
        switch chord.key {
        case .character(let c): insertText(String(c))
        case .special(let key): press(key)
        }
    }

    private func disarm() {
        translator.latch = ModifierLatch()
        bar.update(translator.latch)
    }

    private func send(_ strokes: [KeyStroke]) {
        guard WineSession.shared.state != .ended else { return }
        for stroke in strokes { InputSystem.shared.driverKey(stroke.code, flags: stroke.flags, source: .textKeyboard) }
    }

    #if DEBUG
    /// -ui-show=desktop-demo (UIHook.swift): the accessory bar drawn at a keyboard's width,
    /// with whatever is armed highlighted, for a look at it where there is no iOS keyboard.
    func debugBarImage(width: CGFloat) -> UIImage {
        let demo = KeyboardAccessoryBar()
        demo.frame = CGRect(x: 0, y: 0, width: width, height: KeyboardAccessoryBar.barHeight)
        demo.backgroundColor = .darkGray
        demo.overrideUserInterfaceStyle = .dark
        demo.update(translator.latch)
        demo.layoutIfNeeded()
        return UIGraphicsImageRenderer(bounds: demo.bounds).image { context in demo.layer.render(in: context.cgContext) }
    }
    var debugArmed: [String] { KeyModifier.allCases.filter { translator.latch.isArmed($0) }.map(\.rawValue) }
    #endif
}

/// The first responder while the software keyboard is up. Never visible and never touched.
/// A plain keyboard: Windows programs do their own text handling, so nothing is corrected,
/// capitalised or predicted.
final class KeyboardProxyView: UIView, UIKeyInput {
    var onInsert: ((String) -> Void)?
    var onDelete: (() -> Void)?
    var onFocusChange: ((Bool) -> Void)?
    var accessory: UIView?

    override init(frame: CGRect) {
        super.init(frame: frame)
        backgroundColor = .clear
        isOpaque = false
        isAccessibilityElement = false
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    // Touches at its spot belong to the desktop.
    override func point(inside point: CGPoint, with event: UIEvent?) -> Bool { false }

    override var canBecomeFirstResponder: Bool { true }
    override var inputAccessoryView: UIView? { accessory }

    @discardableResult override func becomeFirstResponder() -> Bool {
        let ok = super.becomeFirstResponder()
        if ok { onFocusChange?(true) }
        return ok
    }

    @discardableResult override func resignFirstResponder() -> Bool {
        let ok = super.resignFirstResponder()
        if ok { onFocusChange?(false) }
        return ok
    }

    // UIKeyInput
    var hasText: Bool { true }       // Backspace always has something to delete over there
    func insertText(_ text: String) { onInsert?(text) }
    func deleteBackward() { onDelete?() }

    // UITextInputTraits
    var autocapitalizationType: UITextAutocapitalizationType = .none
    var autocorrectionType: UITextAutocorrectionType = .no
    var spellCheckingType: UITextSpellCheckingType = .no
    var smartQuotesType: UITextSmartQuotesType = .no
    var smartDashesType: UITextSmartDashesType = .no
    var smartInsertDeleteType: UITextSmartInsertDeleteType = .no
    var inlinePredictionType: UITextInlinePredictionType = .no
    var keyboardType: UIKeyboardType = .default
    var keyboardAppearance: UIKeyboardAppearance = .dark
    var returnKeyType: UIReturnKeyType = .default
    var enablesReturnKeyAutomatically = false
    var isSecureTextEntry = false

    // A hardware keyboard keeps working while this view has the focus: its keys take the
    // desktop view's scan-code path. A press handled here is not passed on, so UIKit does
    // not also turn it into insertText (no double characters).
    override func pressesBegan(_ presses: Set<UIPress>, with event: UIPressesEvent?) {
        if !WineDesktopUIView.sendKeys(presses, up: false) { super.pressesBegan(presses, with: event) }
    }

    override func pressesEnded(_ presses: Set<UIPress>, with event: UIPressesEvent?) {
        if !WineDesktopUIView.sendKeys(presses, up: true) { super.pressesEnded(presses, with: event) }
    }

    override func pressesCancelled(_ presses: Set<UIPress>, with event: UIPressesEvent?) {
        if !WineDesktopUIView.sendKeys(presses, up: true) { super.pressesCancelled(presses, with: event) }
    }
}

/// The row above the iOS keyboard: Esc, Tab, the latching Ctrl / Alt / Shift, arrows,
/// navigation keys and F1-F12 in a strip that scrolls sideways, and a button that puts the
/// keyboard away.
final class KeyboardAccessoryBar: UIInputView {
    var onSpecial: ((SpecialKey) -> Void)?
    var onModifier: ((KeyModifier) -> Void)?
    var onHide: (() -> Void)?

    private var modifierButtons: [KeyModifier: UIButton] = [:]
    static let barHeight: CGFloat = 46

    init() {
        super.init(frame: CGRect(x: 0, y: 0, width: 320, height: Self.barHeight), inputViewStyle: .keyboard)
        autoresizingMask = .flexibleWidth

        let stack = UIStackView()
        stack.axis = .horizontal
        stack.spacing = 5
        stack.alignment = .fill
        stack.translatesAutoresizingMaskIntoConstraints = false
        for key in [SpecialKey.esc, .tab] { stack.addArrangedSubview(keyButton(key)) }
        for modifier in KeyModifier.allCases {
            let button = makeButton(modifier.label) { [weak self] in self?.onModifier?(modifier) }
            button.accessibilityHint = "Applies to the next key"
            modifierButtons[modifier] = button
            stack.addArrangedSubview(button)
        }
        for key in SpecialKey.barKeys { stack.addArrangedSubview(keyButton(key)) }

        let scroll = UIScrollView()
        scroll.showsHorizontalScrollIndicator = false
        scroll.alwaysBounceHorizontal = true
        scroll.translatesAutoresizingMaskIntoConstraints = false
        scroll.addSubview(stack)

        var hideConfiguration = UIButton.Configuration.plain()
        hideConfiguration.image = UIImage(systemName: "keyboard.chevron.compact.down")
        hideConfiguration.baseForegroundColor = .label
        let hide = UIButton(configuration: hideConfiguration, primaryAction: UIAction { [weak self] _ in self?.onHide?() })
        hide.accessibilityLabel = "Hide keyboard"
        hide.translatesAutoresizingMaskIntoConstraints = false

        addSubview(scroll)
        addSubview(hide)
        let content = scroll.contentLayoutGuide, frame = scroll.frameLayoutGuide
        NSLayoutConstraint.activate([
            scroll.leadingAnchor.constraint(equalTo: safeAreaLayoutGuide.leadingAnchor, constant: 6),
            scroll.topAnchor.constraint(equalTo: topAnchor, constant: 5),
            scroll.bottomAnchor.constraint(equalTo: bottomAnchor, constant: -5),
            scroll.trailingAnchor.constraint(equalTo: hide.leadingAnchor, constant: -2),
            hide.trailingAnchor.constraint(equalTo: safeAreaLayoutGuide.trailingAnchor, constant: -4),
            hide.centerYAnchor.constraint(equalTo: centerYAnchor),
            hide.widthAnchor.constraint(equalToConstant: 44),
            stack.leadingAnchor.constraint(equalTo: content.leadingAnchor),
            stack.trailingAnchor.constraint(equalTo: content.trailingAnchor),
            stack.topAnchor.constraint(equalTo: content.topAnchor),
            stack.bottomAnchor.constraint(equalTo: content.bottomAnchor),
            stack.heightAnchor.constraint(equalTo: frame.heightAnchor),
        ])
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    /// Highlights the armed modifiers.
    func update(_ latch: ModifierLatch) {
        for (modifier, button) in modifierButtons {
            let armed = latch.isArmed(modifier)
            guard button.isSelected != armed else { continue }
            button.isSelected = armed
            button.setNeedsUpdateConfiguration()
        }
    }

    private func keyButton(_ key: SpecialKey) -> UIButton {
        makeButton(key.label) { [weak self] in self?.onSpecial?(key) }
    }

    private func makeButton(_ title: String, _ action: @escaping () -> Void) -> UIButton {
        var configuration = UIButton.Configuration.gray()
        configuration.title = title
        configuration.cornerStyle = .medium
        configuration.contentInsets = NSDirectionalEdgeInsets(top: 0, leading: 8, bottom: 0, trailing: 8)
        configuration.titleTextAttributesTransformer = UIConfigurationTextAttributesTransformer { attributes in
            var attributes = attributes
            attributes.font = UIFont.systemFont(ofSize: 15, weight: .medium)
            return attributes
        }
        let button = UIButton(configuration: configuration, primaryAction: UIAction { _ in action() })
        button.changesSelectionAsPrimaryAction = false
        button.configurationUpdateHandler = { button in
            // An armed modifier is filled with the tint colour until the next key uses it.
            var c = button.configuration
            c?.baseBackgroundColor = button.isSelected ? .tintColor : nil
            c?.baseForegroundColor = button.isSelected ? .white : .label
            button.configuration = c
        }
        button.widthAnchor.constraint(greaterThanOrEqualToConstant: 36).isActive = true
        return button
    }
}
