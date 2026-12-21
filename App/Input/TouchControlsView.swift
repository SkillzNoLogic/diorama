import UIKit

/// Over the Windows desktop: the touch controls of the active profile, the on-screen PC
/// keyboard and the pointer of a hardware mouse. Lives in DesktopContainerView above the
/// desktop and does not move when the desktop slides; touches that miss every control fall
/// through to the desktop (point(inside:)).
final class InputOverlayView: UIView {
    private var controlViews: [ControlView] = []
    private var applied: InputProfile?
    private var appliedVisible = true
    private var appliedPad: (slot: Int, attached: Bool) = (0, false)
    private let pointer = UIImageView(image: UIImage(systemName: "cursorarrow"))
    private var keyboard: PCKeyboardView?
    private var link: CADisplayLink?
    private weak var desktop: UIView?
    static let padSource = InputSource.touch("profile")

    /// Adds the overlay to the desktop's container (DesktopView.swift).
    @MainActor static func attach(to container: UIView, desktop: UIView) {
        let overlay = InputOverlayView(frame: container.bounds)
        overlay.autoresizingMask = [.flexibleWidth, .flexibleHeight]
        overlay.desktop = desktop
        container.addSubview(overlay)
    }

    override init(frame: CGRect) {
        super.init(frame: frame)
        isMultipleTouchEnabled = true
        backgroundColor = .clear
        pointer.tintColor = .white
        pointer.layer.shadowColor = UIColor.black.cgColor
        pointer.layer.shadowOpacity = 0.8
        pointer.layer.shadowRadius = 1.5
        pointer.layer.shadowOffset = .zero
        pointer.frame = CGRect(x: 0, y: 0, width: 18, height: 22)
        pointer.isHidden = true
        addSubview(pointer)
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    override func didMoveToWindow() {
        super.didMoveToWindow()
        link?.invalidate()
        link = nil
        guard window != nil else { return }
        InputSystem.shared.overlay = self
        let l = CADisplayLink(target: self, selector: #selector(tick))
        l.add(to: .main, forMode: .common)
        link = l
    }

    // Only the controls and the keyboard take touches.
    override func point(inside point: CGPoint, with event: UIEvent?) -> Bool {
        for v in subviews where !v.isHidden && v.isUserInteractionEnabled && v !== pointer {
            if v.point(inside: convert(point, to: v), with: event) { return true }
        }
        return false
    }

    override func layoutSubviews() {
        super.layoutSubviews()
        for v in controlViews { v.place(in: bounds.size) }
        layoutKeyboard()
    }

    @objc private func tick() {
        let input = InputSystem.shared
        input.tick()
        let running = WineSession.shared.state == .running
        let profile = running ? input.activeProfile : nil
        let visible = input.settings.showTouchControls && !input.builderShown
        if profile != applied || visible != appliedVisible { apply(profile, visible: visible) }
        for v in controlViews { v.frameTick() }
        updateKeyboard(input.pcKeyboardShown && running)
        updatePointer()
    }

    private func apply(_ profile: InputProfile?, visible: Bool) {
        let hub = InputSystem.shared.hub
        let structural = profile?.controls.map(\.id) != applied?.controls.map(\.id) || profile?.id != applied?.id
        if structural || profile?.controls != applied?.controls {
            for v in controlViews { v.removeFromSuperview() }
            controlViews = []
            hub.releaseAll { $0.kind == .touch && $0 != InputSource.touch("desktop") }
            for c in profile?.controls ?? [] {
                let v = ControlView.make(c, padSlot: profile?.padSlot ?? 0)
                insertSubview(v, belowSubview: pointer)
                controlViews.append(v)
                v.place(in: bounds.size)
            }
        }
        // A profile with controller bindings is a controller to Windows while it is active.
        let wantsPad = profile?.usesGamepad == true
        let slot = profile?.padSlot ?? 0
        if appliedPad.attached && (!wantsPad || appliedPad.slot != slot) { hub.detachPad(appliedPad.slot, source: Self.padSource) }
        if wantsPad && !(appliedPad.attached && appliedPad.slot == slot) { hub.attachPad(slot, source: Self.padSource) }
        appliedPad = (slot, wantsPad)
        for v in controlViews { v.isHidden = !visible }
        if !visible { hub.releaseAll { $0.kind == .touch && $0 != InputSource.touch("desktop") } }
        applied = profile
        appliedVisible = visible
    }

    // MARK: PC keyboard

    private func updateKeyboard(_ shown: Bool) {
        if shown, keyboard == nil {
            let k = PCKeyboardView()
            k.onClose = { InputSystem.shared.pcKeyboardShown = false }
            addSubview(k)
            keyboard = k
            layoutKeyboard()
            k.transform = CGAffineTransform(translationX: 0, y: k.bounds.height)
            UIView.animate(withDuration: 0.2) { k.transform = .identity }
            InputSystem.shared.log("input: PC keyboard shown")
        } else if !shown, let k = keyboard {
            keyboard = nil
            k.releaseAll()
            UIView.animate(withDuration: 0.2, animations: { k.transform = CGAffineTransform(translationX: 0, y: k.bounds.height) },
                           completion: { _ in k.removeFromSuperview() })
            InputSystem.shared.log("input: PC keyboard hidden, its keys released")
        }
    }

    private func layoutKeyboard() {
        guard let k = keyboard else { return }
        let landscape = bounds.width > bounds.height
        let height = min(landscape ? bounds.height * 0.55 : bounds.height * 0.36, 360)
        k.frame = CGRect(x: 0, y: bounds.height - height, width: bounds.width, height: height)
    }

    // MARK: hardware mouse pointer

    private func updatePointer() {
        let input = InputSystem.shared
        let show = HardwareInput.mouseConnected && !input.mouseCaptured && wi_display_running() && !PointerLock.isLocked
            && input.cursorState.visible
        pointer.isHidden = !show
        guard show, let desktop else { return }
        let size = wi_display_size()
        let b = desktop.bounds
        guard size.width > 0, b.width > 0 else { return }
        let fit = min(b.width / size.width, b.height / size.height)
        let p = input.mouse.position
        let inDesktop = CGPoint(x: (b.width - size.width * fit) / 2 + p.x * fit, y: (b.height - size.height * fit) / 2 + p.y * fit)
        let q = desktop.convert(inDesktop, to: self)
        pointer.frame.origin = CGPoint(x: q.x - 4, y: q.y - 2)
    }

    // MARK: -input-script

    /// Joystick n (1-based, in profile order) to a thumb offset; nil = lifted.
    func scriptStick(_ n: Int, x: Double?, y: Double?) -> Bool {
        let sticks = controlViews.compactMap { $0 as? JoystickControlView }
        guard n >= 1, n <= sticks.count else { return false }
        if let x, let y { sticks[n - 1].drive(x: x, y: y) } else { sticks[n - 1].lift() }
        return true
    }

    /// Button n (1-based) or the button with that label.
    func scriptButton(_ name: String, down: Bool) -> Bool {
        let buttons = controlViews.compactMap { $0 as? ButtonControlView }
        let target = Int(name).flatMap { $0 >= 1 && $0 <= buttons.count ? buttons[$0 - 1] : nil }
            ?? buttons.first { $0.control.displayLabel.caseInsensitiveCompare(name) == .orderedSame }
        guard let target else { return false }
        target.setPressed(down)
        return true
    }
}

// MARK: - controls

class ControlView: UIView {
    let control: TouchControl
    let padSlot: Int
    var source: InputSource { .touch(control.id.uuidString) }
    let label = UILabel()

    static func make(_ c: TouchControl, padSlot: Int) -> ControlView {
        switch c.kind {
        case .button: ButtonControlView(c, padSlot: padSlot)
        case .joystick: JoystickControlView(c, padSlot: padSlot)
        case .trackpad: TrackpadControlView(c, padSlot: padSlot)
        }
    }

    init(_ c: TouchControl, padSlot: Int) {
        control = c
        self.padSlot = padSlot
        super.init(frame: .zero)
        isMultipleTouchEnabled = false
        isExclusiveTouch = false
        label.text = c.displayLabel
        label.textColor = .white
        label.font = .systemFont(ofSize: 14, weight: .semibold)
        label.textAlignment = .center
        label.adjustsFontSizeToFitWidth = true
        label.minimumScaleFactor = 0.5
        label.layer.shadowColor = UIColor.black.cgColor
        label.layer.shadowOpacity = 0.6
        label.layer.shadowRadius = 1
        label.layer.shadowOffset = .zero
        addSubview(label)
        isAccessibilityElement = true
        accessibilityLabel = c.displayLabel.isEmpty ? c.kind.label : c.displayLabel
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    var color: UIColor { UIColor(hex: control.style.color) ?? .white }

    func place(in size: CGSize) {
        let w = control.size, h = control.height ?? control.size
        let cx = control.x * size.width, cy = control.y * size.height
        // keep it on screen
        let x = min(max(cx - w / 2, 0), max(size.width - w, 0)), y = min(max(cy - h / 2, 0), max(size.height - h, 0))
        frame = CGRect(x: x, y: y, width: w, height: h)
        label.frame = bounds.insetBy(dx: 4, dy: 4)
        styleShape()
    }

    func styleShape() {
        switch control.style.shape {
        case .circle: layer.cornerRadius = min(bounds.width, bounds.height) / 2
        case .capsule: layer.cornerRadius = min(bounds.width, bounds.height) / 2
        case .roundedRect: layer.cornerRadius = min(bounds.width, bounds.height) * 0.22
        }
    }

    /// Per frame (analogue sticks routed to the mouse move it here).
    func frameTick() {}

    func set(_ actions: [InputAction]) {
        InputSystem.shared.hub.setHeld(actions.map { InputTarget($0, padSlot: padSlot) }, source: source)
    }
}

final class ButtonControlView: ControlView {
    private var touches = Set<UITouch>()
    private var toggled = false
    private var scriptHeld = false
    private let feedback = UIImpactFeedbackGenerator(style: .light)

    override init(_ c: TouchControl, padSlot: Int) {
        super.init(c, padSlot: padSlot)
        isMultipleTouchEnabled = true
        layer.borderWidth = 2
        refresh()
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    private var pressed: Bool { control.button?.toggle == true ? toggled : !touches.isEmpty || scriptHeld }

    private func refresh() {
        let c = color
        backgroundColor = c.withAlphaComponent(control.style.opacity * (pressed ? 1.6 : 0.6))
        layer.borderColor = c.withAlphaComponent(min(control.style.opacity * 2, 1)).cgColor
        transform = pressed ? CGAffineTransform(scaleX: 0.94, y: 0.94) : .identity
    }

    private func sync() {
        set(pressed ? control.button?.actions ?? [] : [])
        refresh()
    }

    func setPressed(_ down: Bool) {
        if control.button?.toggle == true { if down { toggled.toggle() } } else { scriptHeld = down }
        sync()
    }

    override func touchesBegan(_ t: Set<UITouch>, with event: UIEvent?) {
        let wasEmpty = touches.isEmpty
        touches.formUnion(t)
        if wasEmpty {
            if control.button?.toggle == true { toggled.toggle() }
            feedback.impactOccurred()
        }
        sync()
    }

    override func touchesEnded(_ t: Set<UITouch>, with event: UIEvent?) { touches.subtract(t); sync() }
    override func touchesCancelled(_ t: Set<UITouch>, with event: UIEvent?) { touches.subtract(t); sync() }
}

final class JoystickControlView: ControlView {
    private var tracker: JoystickTracker
    private var touch: UITouch?
    private var centre = CGPoint.zero
    private let knob = UIView()
    private let ring = CAShapeLayer()
    private var analog = (x: 0.0, y: 0.0)
    private var lastFrame = CACurrentMediaTime()
    private var config: JoystickConfig { control.joystick ?? JoystickConfig() }

    override init(_ c: TouchControl, padSlot: Int) {
        let j = c.joystick ?? JoystickConfig()
        tracker = JoystickTracker(mode: j.mode, deadZone: j.deadZone, hysteresis: j.hysteresis)
        super.init(c, padSlot: padSlot)
        layer.addSublayer(ring)
        knob.isUserInteractionEnabled = false
        addSubview(knob)
        label.isHidden = true
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    override func place(in size: CGSize) {
        super.place(in: size)
        layer.cornerRadius = bounds.width / 2
        let c = color
        backgroundColor = c.withAlphaComponent(control.style.opacity * 0.5)
        layer.borderWidth = 2
        layer.borderColor = c.withAlphaComponent(min(control.style.opacity * 2, 1)).cgColor
        let k = bounds.width * 0.42
        knob.bounds = CGRect(x: 0, y: 0, width: k, height: k)
        knob.layer.cornerRadius = k / 2
        knob.backgroundColor = c.withAlphaComponent(min(control.style.opacity * 2.2, 0.9))
        // dead zone ring
        let dz = bounds.width / 2 * config.deadZone
        ring.path = UIBezierPath(ovalIn: CGRect(x: bounds.midX - dz, y: bounds.midY - dz, width: dz * 2, height: dz * 2)).cgPath
        ring.fillColor = UIColor.clear.cgColor
        ring.strokeColor = c.withAlphaComponent(0.25).cgColor
        centre = CGPoint(x: bounds.midX, y: bounds.midY)
        knob.center = centre
    }

    override func touchesBegan(_ t: Set<UITouch>, with event: UIEvent?) {
        guard touch == nil, let first = t.first else { return }
        touch = first
        centre = config.floating ? first.location(in: self) : CGPoint(x: bounds.midX, y: bounds.midY)
        follow(first.location(in: self))
    }

    override func touchesMoved(_ t: Set<UITouch>, with event: UIEvent?) {
        guard let touch, t.contains(touch) else { return }
        follow(touch.location(in: self))
    }

    override func touchesEnded(_ t: Set<UITouch>, with event: UIEvent?) { if let touch, t.contains(touch) { lift() } }
    override func touchesCancelled(_ t: Set<UITouch>, with event: UIEvent?) { if let touch, t.contains(touch) { lift() } }

    private func follow(_ p: CGPoint) {
        let r = bounds.width / 2
        let dx = (p.x - centre.x) / r, dy = (p.y - centre.y) / r
        drive(x: dx, y: -dy)
    }

    /// x right, y up, fractions of the radius (the touch path and -input-script).
    func drive(x: Double, y: Double) {
        let len = hypot(x, y)
        let cx = len > 1 ? x / len : x, cy = len > 1 ? y / len : y
        let r = bounds.width / 2
        knob.center = CGPoint(x: centre.x + cx * r * 0.6, y: centre.y - cy * r * 0.6)
        let j = config
        if j.mode == .analog {
            let v = AnalogShaper.shape(x: cx, y: cy, deadZone: j.deadZone, sensitivity: j.sensitivity)
            analog = v
            let hub = InputSystem.shared.hub
            switch j.analogTarget {
            case .leftStick: hub.setPadAnalog(padSlot, source: source, PadAnalog(lx: v.x, ly: v.y))
            case .rightStick: hub.setPadAnalog(padSlot, source: source, PadAnalog(rx: v.x, ry: v.y))
            case .mouse: break      // frameTick moves it
            }
        } else {
            let before = tracker.direction
            let d = tracker.update(x: cx, y: cy)
            if d != before { set(d.map { j.bindings.actions(for: $0) } ?? []) }
        }
    }

    func lift() {
        touch = nil
        tracker.reset()
        analog = (0, 0)
        centre = CGPoint(x: bounds.midX, y: bounds.midY)
        UIView.animate(withDuration: 0.08) { self.knob.center = self.centre }
        InputSystem.shared.hub.releaseAll(source)        // keys, and the stick back to the centre
    }

    override func frameTick() {
        let now = CACurrentMediaTime()
        let dt = min(now - lastFrame, 0.05)
        lastFrame = now
        guard config.mode == .analog, config.analogTarget == .mouse, analog.x != 0 || analog.y != 0 else { return }
        let speed = 900.0 * config.sensitivity
        InputSystem.shared.mouse.motion(dx: analog.x * speed * dt, dy: -analog.y * speed * dt)
    }
}

final class TrackpadControlView: ControlView {
    private var touch: UITouch?
    private var last = CGPoint.zero
    private var start = CGPoint.zero
    private var began = 0.0

    override init(_ c: TouchControl, padSlot: Int) {
        super.init(c, padSlot: padSlot)
        layer.borderWidth = 1.5
        label.font = .systemFont(ofSize: 12, weight: .medium)
        label.alpha = 0.6
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    override func place(in size: CGSize) {
        super.place(in: size)
        let c = color
        backgroundColor = c.withAlphaComponent(control.style.opacity)
        layer.borderColor = c.withAlphaComponent(min(control.style.opacity * 2.5, 0.6)).cgColor
    }

    override func touchesBegan(_ t: Set<UITouch>, with event: UIEvent?) {
        guard touch == nil, let first = t.first else { return }
        touch = first
        last = first.location(in: self)
        start = last
        began = CACurrentMediaTime()
    }

    override func touchesMoved(_ t: Set<UITouch>, with event: UIEvent?) {
        guard let touch, t.contains(touch) else { return }
        let p = touch.location(in: self)
        let s = control.trackpad?.sensitivity ?? 1.5
        // precise (coalesced) samples: no lost motion at 120 Hz
        var prev = last
        for c in event?.coalescedTouches(for: touch) ?? [touch] {
            let q = c.location(in: self)
            InputSystem.shared.mouse.motion(dx: (q.x - prev.x) * s, dy: (q.y - prev.y) * s)
            prev = q
        }
        last = p
    }

    override func touchesEnded(_ t: Set<UITouch>, with event: UIEvent?) {
        guard let touch, t.contains(touch) else { return }
        self.touch = nil
        let p = touch.location(in: self)
        if control.trackpad?.tapClick != false, CACurrentMediaTime() - began < 0.25, hypot(p.x - start.x, p.y - start.y) < 8 {
            let hub = InputSystem.shared.hub
            hub.press(.mouse(.left), source: source)
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.05) { hub.release(.mouse(.left), source: self.source) }
        }
    }

    override func touchesCancelled(_ t: Set<UITouch>, with event: UIEvent?) { touch = nil }
}

extension UIColor {
    convenience init?(hex: String) {
        guard ProfileCodec.isColor(hex), let v = UInt32(hex.dropFirst(), radix: 16) else { return nil }
        self.init(red: CGFloat((v >> 16) & 0xff) / 255, green: CGFloat((v >> 8) & 0xff) / 255, blue: CGFloat(v & 0xff) / 255, alpha: 1)
    }

    var hexString: String {
        var r: CGFloat = 0, g: CGFloat = 0, b: CGFloat = 0, a: CGFloat = 0
        getRed(&r, green: &g, blue: &b, alpha: &a)
        return String(format: "#%02X%02X%02X", Int(min(max(r, 0), 1) * 255), Int(min(max(g, 0), 1) * 255), Int(min(max(b, 0), 1) * 255))
    }
}
