import CoreHaptics
import Foundation
import GameController

/// Hardware keyboard, mouse and game controllers (GameController framework) -> the hub.
/// Callbacks run on the input queue (`handlerQueue`), not on the main thread: a key or a
/// stick reaches the driver without waiting for UIKit. The -input-script actions key:,
/// mouse: and pad: enter here too, at the same level as the device callbacks.
final class HardwareInput: @unchecked Sendable {
    private let hub: InputHub
    private let mouse: MouseRouter
    private let queue: DispatchQueue
    private var started = false

    // ---- state touched on `queue` only -----------------------------------------------------
    private var keyboardActive = false          // the GCKeyboard delivered at least one key
    private var pads: [Int: Pad] = [:]          // slot -> controller
    private var mapping = ControllerMapping.standard
    private var mouseSensitivity = 1.0
    private var controllersEnabled = true
    private var scrollResidual = 0.0, hScrollResidual = 0.0
    private var motionTimer: DispatchSourceTimer?
    private var rumbleTimer: DispatchSourceTimer?

    /// A hardware mouse is connected (the desktop view ignores the touches iPadOS makes from
    /// its clicks then: the clicks come from GCMouse). Any thread.
    nonisolated(unsafe) static var mouseConnected = false

    private final class Pad {
        let slot: Int
        let controller: GCController?          // nil: a virtual one (-input-script pad:)
        let name: String
        var mapper: ControllerMapper
        var snapshot = ControllerSnapshot()
        var velocity = (x: 0.0, y: 0.0)
        var rumbleSerial: UInt32 = 0
        var engine: CHHapticEngine?
        var player: CHHapticAdvancedPatternPlayer?
        var source: InputSource { .controller(slot) }

        init(slot: Int, controller: GCController?, name: String, mapping: ControllerMapping) {
            self.slot = slot
            self.controller = controller
            self.name = name
            mapper = ControllerMapper(mapping: mapping, slot: slot)
        }
    }

    init(hub: InputHub, mouse: MouseRouter, queue: DispatchQueue) {
        self.hub = hub
        self.mouse = mouse
        self.queue = queue
    }

    private func log(_ s: String) { DispatchQueue.main.async { MainActor.assumeIsolated { InputSystem.shared.log(s) } } }

    /// Starts watching devices (idempotent).
    @MainActor func start() {
        settingsChanged()
        profileChanged()
        guard !started else { return }
        started = true
        let center = NotificationCenter.default
        center.addObserver(forName: .GCKeyboardDidConnect, object: nil, queue: nil) { [weak self] note in
            guard let self, let kb = note.object as? GCKeyboard else { return }
            self.queue.async { self.attachKeyboard(kb) }
        }
        center.addObserver(forName: .GCKeyboardDidDisconnect, object: nil, queue: nil) { [weak self] _ in
            guard let self else { return }
            self.queue.async {
                self.keyboardActive = false
                self.hub.releaseAll { $0.kind == .hardwareKeyboard }
                self.log("input: keyboard disconnected, its keys released")
                self.publishDevices()
            }
        }
        center.addObserver(forName: .GCMouseDidConnect, object: nil, queue: nil) { [weak self] note in
            guard let self, let m = note.object as? GCMouse else { return }
            self.queue.async { self.attachMouse(m) }
        }
        center.addObserver(forName: .GCMouseDidDisconnect, object: nil, queue: nil) { [weak self] _ in
            guard let self else { return }
            self.queue.async {
                Self.mouseConnected = GCMouse.mice().count > 0
                self.hub.releaseAll(.mouse)
                self.log("input: mouse disconnected, its buttons released")
                self.publishDevices()
            }
        }
        center.addObserver(forName: .GCControllerDidConnect, object: nil, queue: nil) { [weak self] note in
            guard let self, let c = note.object as? GCController else { return }
            self.queue.async { self.attachController(c) }
        }
        center.addObserver(forName: .GCControllerDidDisconnect, object: nil, queue: nil) { [weak self] note in
            guard let self, let c = note.object as? GCController else { return }
            self.queue.async { self.detachController(c) }
        }
        // Already connected before the run started.
        queue.async {
            if let kb = GCKeyboard.coalesced { self.attachKeyboard(kb) }
            for m in GCMouse.mice() { self.attachMouse(m) }
            for c in GCController.controllers() { self.attachController(c) }
            self.publishDevices()
        }
    }

    /// Main thread: the active profile changed (it may carry its own controller mapping).
    @MainActor func profileChanged() { applyMapping() }

    @MainActor func settingsChanged() {
        let s = InputSystem.shared.settings
        queue.async {
            self.mouseSensitivity = s.mouseSensitivity
            if self.controllersEnabled != s.controllersEnabled {
                self.controllersEnabled = s.controllersEnabled
                if !s.controllersEnabled { for pad in self.pads.values where pad.controller != nil { self.remove(pad) } }
                else { for c in GCController.controllers() { self.attachController(c) } }
            }
        }
        applyMapping()
    }

    @MainActor private func applyMapping() {
        let m = InputSystem.shared.activeProfile?.controller ?? InputSystem.shared.settings.controller
        queue.async {
            guard m != self.mapping else { return }
            self.mapping = m
            for pad in self.pads.values {
                self.hub.releaseAll(pad.source)
                pad.mapper = ControllerMapper(mapping: m, slot: pad.slot)
                self.apply(pad)
            }
        }
    }

    /// Main thread. Everything held by devices is released (the hub did it already); stop the motors.
    @MainActor func focusLost() {
        queue.async {
            for pad in self.pads.values {
                pad.snapshot = ControllerSnapshot()
                pad.velocity = (0, 0)
                self.setRumble(pad, left: 0, right: 0)
            }
        }
    }

    private func publishDevices() {
        let pads = self.pads.values.sorted { $0.slot < $1.slot }.map { "\($0.name) (player \($0.slot + 1))" }
        let kb = GCKeyboard.coalesced != nil ? "Keyboard" : nil
        let m = GCMouse.mice().first.map { $0.vendorName ?? "Mouse" }
        DispatchQueue.main.async { MainActor.assumeIsolated { InputSystem.shared.devicesChanged(controllers: pads, keyboard: kb, mouse: m) } }
    }

    // MARK: keyboard

    private func attachKeyboard(_ kb: GCKeyboard) {
        kb.handlerQueue = queue
        kb.keyboardInput?.keyChangedHandler = { [weak self] _, _, code, pressed in
            guard let self else { return }
            if !self.keyboardActive {
                self.keyboardActive = true
                // UIPress had it until now: whatever it holds is GCKeyboard's from here on
                self.hub.releaseAll { $0 == HardwareInput.uiPressSource }
            }
            guard let key = PCKeyTable.key(hidUsage: code.rawValue) else { return }
            if pressed { self.hub.press(key, source: .hardwareKeyboard) } else { self.hub.release(key, source: .hardwareKeyboard) }
        }
        log("input: hardware keyboard connected (GCKeyboard)")
        publishDevices()
    }

    static let uiPressSource = InputSource(kind: .hardwareKeyboard, id: "uipress")

    /// UIPress fallback (the desktop view's pressesBegan / Ended). Returns false if the press is
    /// not a key the hub knows (UIKit should handle it). While GCKeyboard delivers keys, the
    /// presses are swallowed: the same keys come through GCKeyboard.
    func uiPress(usage: Int, down: Bool) -> Bool {
        guard let key = PCKeyTable.key(hidUsage: usage) else { return false }
        let gcActive = queue.sync { keyboardActive }
        if gcActive { return true }
        if down { hub.press(key, source: Self.uiPressSource) } else { hub.release(key, source: Self.uiPressSource) }
        return true
    }

    /// -input-script key: (as GCKeyboard would report it).
    func keyboardKey(_ key: PCKey, down: Bool) {
        queue.async { if down { self.hub.press(key, source: .hardwareKeyboard) } else { self.hub.release(key, source: .hardwareKeyboard) } }
    }

    // MARK: mouse

    private func attachMouse(_ m: GCMouse) {
        m.handlerQueue = queue
        Self.mouseConnected = true
        guard let input = m.mouseInput else { return }
        input.mouseMovedHandler = { [weak self] _, dx, dy in self?.moved(dx: Double(dx), dy: Double(dy)) }
        input.leftButton.pressedChangedHandler = { [weak self] _, _, p in self?.button(.left, p) }
        input.rightButton?.pressedChangedHandler = { [weak self] _, _, p in self?.button(.right, p) }
        input.middleButton?.pressedChangedHandler = { [weak self] _, _, p in self?.button(.middle, p) }
        for (i, b) in (input.auxiliaryButtons ?? []).prefix(2).enumerated() {
            b.pressedChangedHandler = { [weak self] _, _, p in self?.button(i == 0 ? .x1 : .x2, p) }
        }
        input.scroll.valueChangedHandler = { [weak self] _, x, y in self?.scrolled(dx: Double(x), dy: Double(y)) }
        log("input: mouse connected (GCMouse \(m.vendorName ?? "?"), \(input.auxiliaryButtons?.count ?? 0) extra buttons)")
        publishDevices()
    }

    // on `queue`; GCMouse: y up-positive
    private func moved(dx: Double, dy: Double) { mouse.motion(dx: dx * mouseSensitivity, dy: -dy * mouseSensitivity) }
    private func button(_ b: MouseButton, _ pressed: Bool) {
        if pressed { hub.press(.mouse(b), source: .mouse) } else { hub.release(.mouse(b), source: .mouse) }
    }
    // Scroll values: 10 per notch assumed (not measured with a real mouse yet); y up = away from the user.
    private func scrolled(dx: Double, dy: Double) {
        scrollResidual += dy * 12
        hScrollResidual += dx * 12
        let v = Int(scrollResidual.rounded(.towardZero)), h = Int(hScrollResidual.rounded(.towardZero))
        scrollResidual -= Double(v)
        hScrollResidual -= Double(h)
        hub.wheel(dy: v, dx: h)
    }

    /// -input-script mouse: (GCMouse units: y up-positive as GCMouse reports it; the script
    /// gives screen direction, y down).
    func mouseMoved(dx: Double, dy: Double) { queue.async { self.moved(dx: dx, dy: -dy) } }
    func mouseButton(_ b: MouseButton, down: Bool) { queue.async { self.button(b, down) } }
    func mouseScroll(dx: Double, dy: Double) { queue.async { self.scrolled(dx: dx, dy: dy) } }

    // MARK: controllers

    private func freeSlot() -> Int? { (0..<InputHub.padSlots).first { pads[$0] == nil } }

    private func attachController(_ c: GCController) {
        guard controllersEnabled, c.extendedGamepad != nil || c.microGamepad != nil else { return }
        guard !pads.values.contains(where: { $0.controller === c }) else { return }
        guard let slot = freeSlot() else { log("input: controller \(c.vendorName ?? "?") ignored: 4 in use"); return }
        c.handlerQueue = queue
        c.playerIndex = GCControllerPlayerIndex(rawValue: slot) ?? .indexUnset
        let pad = Pad(slot: slot, controller: c, name: c.vendorName ?? c.productCategory, mapping: mapping)
        pads[slot] = pad
        hub.attachPad(slot, source: pad.source)
        if let gp = c.extendedGamepad {
            gp.valueChangedHandler = { [weak self, weak pad] gamepad, _ in
                guard let self, let pad else { return }
                pad.snapshot = Self.snapshot(gamepad)
                self.apply(pad)
            }
        } else if let micro = c.microGamepad {
            micro.reportsAbsoluteDpadValues = true
            micro.valueChangedHandler = { [weak self, weak pad] g, _ in
                guard let self, let pad else { return }
                var s = ControllerSnapshot()
                s.lx = Double(g.dpad.xAxis.value); s.ly = Double(g.dpad.yAxis.value)
                if g.buttonA.isPressed { s.buttons.insert(.a) }
                if g.buttonX.isPressed { s.buttons.insert(.x) }
                if g.buttonMenu.isPressed { s.buttons.insert(.menu) }
                pad.snapshot = s
                self.apply(pad)
            }
        }
        startRumblePolling()
        log("input: controller \(pad.name) (\(c.productCategory)) connected as XInput player \(slot + 1)")
        publishDevices()
    }

    private func detachController(_ c: GCController) {
        guard let pad = pads.values.first(where: { $0.controller === c }) else { return }
        remove(pad)
        log("input: controller \(pad.name) disconnected, player \(pad.slot + 1) released")
    }

    private func remove(_ pad: Pad) {
        setRumble(pad, left: 0, right: 0)
        hub.releaseAll(pad.source)
        hub.detachPad(pad.slot, source: pad.source)
        pads[pad.slot] = nil
        publishDevices()
    }

    static func snapshot(_ g: GCExtendedGamepad) -> ControllerSnapshot {
        var s = ControllerSnapshot()
        func on(_ b: GCControllerButtonInput?, _ e: ControllerElement) { if b?.isPressed == true { s.buttons.insert(e) } }
        on(g.buttonA, .a); on(g.buttonB, .b); on(g.buttonX, .x); on(g.buttonY, .y)
        on(g.leftShoulder, .lb); on(g.rightShoulder, .rb)
        on(g.leftThumbstickButton, .l3); on(g.rightThumbstickButton, .r3)
        on(g.buttonMenu, .menu); on(g.buttonOptions, .options); on(g.buttonHome, .home)
        on(g.dpad.up, .up); on(g.dpad.down, .down); on(g.dpad.left, .left); on(g.dpad.right, .right)
        s.lx = Double(g.leftThumbstick.xAxis.value); s.ly = Double(g.leftThumbstick.yAxis.value)
        s.rx = Double(g.rightThumbstick.xAxis.value); s.ry = Double(g.rightThumbstick.yAxis.value)
        s.lt = Double(g.leftTrigger.value); s.rt = Double(g.rightTrigger.value)
        return s
    }

    // on `queue`
    private func apply(_ pad: Pad) {
        let r = pad.mapper.map(pad.snapshot)
        hub.setHeld(r.held, source: pad.source)
        hub.setPadAnalog(pad.slot, source: pad.source, r.analog)
        pad.velocity = r.mouseVelocity
        if r.mouseVelocity.x != 0 || r.mouseVelocity.y != 0 { startMotion() }
    }

    /// Sticks routed to the mouse: motion at 120 Hz while one is deflected.
    private func startMotion() {
        guard motionTimer == nil else { return }
        let t = DispatchSource.makeTimerSource(queue: queue)
        let dt = 1.0 / 120
        t.schedule(deadline: .now(), repeating: dt, leeway: .milliseconds(1))
        t.setEventHandler { [weak self] in
            guard let self else { return }
            var vx = 0.0, vy = 0.0
            for p in self.pads.values { vx += p.velocity.x; vy += p.velocity.y }
            if vx == 0 && vy == 0 { self.motionTimer?.cancel(); self.motionTimer = nil; return }
            self.mouse.motion(dx: vx * dt, dy: vy * dt)
        }
        t.resume()
        motionTimer = t
    }

    // -input-script pad: a controller without hardware, through the same mapping
    func connectVirtual(_ n: Int) {
        queue.async {
            guard self.pads[n] == nil else { return }
            let pad = Pad(slot: n, controller: nil, name: "Virtual controller", mapping: self.mapping)
            self.pads[n] = pad
            self.hub.attachPad(n, source: pad.source)
            self.startRumblePolling()
            self.log("input: virtual controller connected as XInput player \(n + 1)")
            self.publishDevices()
        }
    }

    func disconnectVirtual(_ n: Int) {
        queue.async {
            guard let pad = self.pads[n], pad.controller == nil else { return }
            self.remove(pad)
            self.log("input: virtual controller \(n + 1) disconnected")
        }
    }

    func virtualButton(_ n: Int, _ e: ControllerElement, down: Bool) {
        queue.async {
            guard let pad = self.pads[n] else { return }
            if e == .lt { pad.snapshot.lt = down ? 1 : 0 } else if e == .rt { pad.snapshot.rt = down ? 1 : 0 }
            else if down { pad.snapshot.buttons.insert(e) } else { pad.snapshot.buttons.remove(e) }
            self.apply(pad)
        }
    }

    func virtualAxis(_ n: Int, _ axis: String, _ v: Double) {
        queue.async {
            guard let pad = self.pads[n] else { return }
            switch axis {
            case "lx": pad.snapshot.lx = v
            case "ly": pad.snapshot.ly = v
            case "rx": pad.snapshot.rx = v
            case "ry": pad.snapshot.ry = v
            case "lt": pad.snapshot.lt = max(v, 0)
            case "rt": pad.snapshot.rt = max(v, 0)
            default: return
            }
            self.apply(pad)
        }
    }

    // MARK: rumble (XInputSetState -> the controller's motors)

    private func startRumblePolling() {
        guard rumbleTimer == nil else { return }
        let t = DispatchSource.makeTimerSource(queue: queue)
        t.schedule(deadline: .now(), repeating: 1.0 / 30, leeway: .milliseconds(5))
        t.setEventHandler { [weak self] in
            guard let self else { return }
            if self.pads.isEmpty { self.rumbleTimer?.cancel(); self.rumbleTimer = nil; return }
            for pad in self.pads.values {
                var left: UInt16 = 0, right: UInt16 = 0
                let serial = wi_input_rumble(Int32(pad.slot), &left, &right)
                guard serial != pad.rumbleSerial else { continue }
                pad.rumbleSerial = serial
                self.setRumble(pad, left: left, right: right)
            }
        }
        t.resume()
        rumbleTimer = t
    }

    private func setRumble(_ pad: Pad, left: UInt16, right: UInt16) {
        let intensity = Float(max(left, right)) / 65535
        if pad.controller == nil || !mapping.rumble {
            if intensity > 0 || pad.player != nil {
                log(String(format: "input: rumble player %d left %u right %u%@", pad.slot + 1, left, right,
                           pad.controller == nil ? " (virtual controller)" : " (rumble off in settings)"))
            }
            return
        }
        guard let controller = pad.controller, let haptics = controller.haptics else { return }
        do {
            if intensity <= 0.001 {
                try pad.player?.stop(atTime: CHHapticTimeImmediate)
                pad.player = nil
                return
            }
            if pad.engine == nil {
                pad.engine = haptics.createEngine(withLocality: .default)
                try pad.engine?.start()
            }
            // the high-frequency motor makes it sharper
            let sharpness = Float(right) / Float(max(Int(left) + Int(right), 1))
            if let player = pad.player {
                try player.sendParameters([CHHapticDynamicParameter(parameterID: .hapticIntensityControl, value: intensity, relativeTime: 0),
                                           CHHapticDynamicParameter(parameterID: .hapticSharpnessControl, value: sharpness, relativeTime: 0)],
                                          atTime: CHHapticTimeImmediate)
            } else if let engine = pad.engine {
                let event = CHHapticEvent(eventType: .hapticContinuous,
                                          parameters: [CHHapticEventParameter(parameterID: .hapticIntensity, value: 1),
                                                       CHHapticEventParameter(parameterID: .hapticSharpness, value: 0.5)],
                                          relativeTime: 0, duration: 60)
                let player = try engine.makeAdvancedPlayer(with: CHHapticPattern(events: [event], parameters: []))
                player.loopEnabled = true
                try player.start(atTime: CHHapticTimeImmediate)
                try player.sendParameters([CHHapticDynamicParameter(parameterID: .hapticIntensityControl, value: intensity, relativeTime: 0),
                                           CHHapticDynamicParameter(parameterID: .hapticSharpnessControl, value: sharpness, relativeTime: 0)],
                                          atTime: CHHapticTimeImmediate)
                pad.player = player
            }
        } catch {
            log("input: rumble on player \(pad.slot + 1) failed: \(error.localizedDescription)")
        }
    }
}
