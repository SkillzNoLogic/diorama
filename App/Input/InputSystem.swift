import Foundation
import Observation
import UIKit

/// User settings of the input system (Settings > Keyboard and mouse / Controllers), kept in
/// UserDefaults as JSON.
struct InputSettings: Codable, Equatable {
    var keyRepeat = KeyRepeatSettings()
    var capture: CaptureMode = .auto
    /// Hardware mouse: desktop pixels per point of motion.
    var mouseSensitivity = 1.0
    /// Touch controls are drawn over the game (the session menu toggles it too).
    var showTouchControls = true
    /// A controller's default mapping (a profile can have its own).
    var controller = ControllerMapping.standard
    /// The XInput slots controllers get, in connection order.
    var controllersEnabled = true
    var onScreenKeyboardOpacity = 0.92

    static let key = "WiniOS.InputSettings"

    static func load() -> InputSettings {
        guard let data = UserDefaults.standard.data(forKey: key),
              let s = try? JSONDecoder().decode(InputSettings.self, from: data) else { return InputSettings() }
        return s
    }

    func save() {
        if let data = try? JSONEncoder().encode(self) { UserDefaults.standard.set(data, forKey: Self.key) }
    }
}

/// Sends the hub's key repeats when they are due (a one-shot timer on the input queue,
/// re-armed from what InputHub.tick() returns).
final class RepeatDriver: @unchecked Sendable {
    private let hub: InputHub
    private let queue: DispatchQueue
    private var timer: DispatchSourceTimer?      // only touched on `queue`

    init(hub: InputHub, queue: DispatchQueue) {
        self.hub = hub
        self.queue = queue
    }

    func armed(_ due: Double) { queue.async { self.schedule(due) } }

    private func schedule(_ due: Double) {
        if timer == nil {
            let t = DispatchSource.makeTimerSource(flags: .strict, queue: queue)
            t.setEventHandler { [weak self] in
                guard let self else { return }
                if let next = self.hub.tick() { self.schedule(next) }
            }
            t.resume()
            timer = t
        }
        let delay = max(due - ProcessInfo.processInfo.systemUptime, 0)
        timer?.schedule(deadline: .now() + delay, leeway: .milliseconds(2))
    }
}

/// Where hardware-mouse and mouse-look motion goes: relative motion (raw input) while the
/// mouse is captured, an absolute pointer otherwise. Any thread.
final class MouseRouter: @unchecked Sendable {
    private let lock = NSLock()
    private let hub: InputHub
    private var captured = false
    private var x = 0.0, y = 0.0
    private var desktop = CGSize.zero

    init(hub: InputHub) { self.hub = hub }

    var isCaptured: Bool { lock.withLock { captured } }
    var position: CGPoint { lock.withLock { CGPoint(x: x, y: y) } }

    func setCaptured(_ c: Bool) { lock.withLock { captured = c } }
    func setDesktop(_ size: CGSize) { lock.withLock { desktop = size } }

    /// Someone else moved the pointer to an absolute place (a touch on the desktop).
    func absoluteMoved(x nx: Int32, y ny: Int32) { lock.withLock { x = Double(nx); y = Double(ny) } }

    /// Motion in desktop pixels.
    func motion(dx: Double, dy: Double) {
        let (cap, ax, ay): (Bool, Int, Int) = lock.withLock {
            if captured { return (true, 0, 0) }
            x = min(max(x + dx, 0), max(Double(desktop.width) - 1, 0))
            y = min(max(y + dy, 0), max(Double(desktop.height) - 1, 0))
            return (false, Int(x.rounded(.down)), Int(y.rounded(.down)))
        }
        if cap { hub.moveMouse(dx: dx, dy: dy) } else { hub.moveMouseTo(x: ax, y: ay) }
    }
}

/// The input system of a run: the hub and its sink, the profiles, the hardware sources, the
/// launch-argument script, the release-everything rules. Desktop, overlay, builder and
/// settings all talk to this one object.
@Observable
@MainActor
final class InputSystem {
    static let shared = InputSystem()

    @ObservationIgnored let hub = InputHub()
    @ObservationIgnored let sink = WineInputSink()
    @ObservationIgnored let mouse: MouseRouter
    @ObservationIgnored let queue = DispatchQueue(label: "WiniOS.input", qos: .userInteractive)
    @ObservationIgnored private let logQueue = DispatchQueue(label: "WiniOS.input.log", qos: .utility)
    @ObservationIgnored private let storage = ProfileStorage.standard
    @ObservationIgnored private(set) var hardware: HardwareInput!

    private(set) var profiles: [InputProfile] = []
    private(set) var assignments: [String: UUID] = [:]
    /// The profile the overlay shows now.
    var activeProfileID: UUID? {
        didSet {
            guard activeProfileID != oldValue else { return }
            hub.releaseAll { $0.kind == .touch }            // nothing a control held stays down
            hardware?.profileChanged()
            log("input: profile \(activeProfile?.name ?? "none")")
        }
    }
    var activeProfile: InputProfile? { profiles.first { $0.id == activeProfileID } }
    var settings = InputSettings.load() {
        didSet {
            settings.save()
            hub.setRepeat(settings.keyRepeat)
            hardware?.settingsChanged()
            updateCapture()
        }
    }
    /// The on-screen PC keyboard is up.
    var pcKeyboardShown = false {
        didSet { if !pcKeyboardShown && oldValue { hub.releaseAll { $0.kind == .pcKeyboard } } }
    }
    /// The Input Builder is open over the running program.
    var builderShown = false
    private(set) var mouseCaptured = false
    private(set) var cursorState = wi_cursor_state(known: false, visible: true, clipped: false, clip_left: 0, clip_top: 0,
                                                   clip_right: 0, clip_bottom: 0, serial: 0, warp_serial: 0, warp_x: 0, warp_y: 0)
    /// The program the run is for: "<bottle id>|<path>" (per-game profiles).
    private(set) var programKey: String?
    private(set) var programTitle: String?
    private(set) var connectedControllers: [String] = []
    private(set) var hardwareKeyboardName: String?
    private(set) var hardwareMouseName: String?

    @ObservationIgnored private var logging = false
    @ObservationIgnored private var script: [InputScriptStep] = []
    @ObservationIgnored private var scriptStart: Date?
    @ObservationIgnored private var observers: [NSObjectProtocol] = []
    @ObservationIgnored private var endedHandled = false

    private init() {
        mouse = MouseRouter(hub: hub)
        hub.setSink(sink)
        hub.setRepeat(settings.keyRepeat)
        let mouse = self.mouse
        sink.onAbsolute = { x, y in mouse.absoluteMoved(x: x, y: y) }
        let hub = self.hub
        let queue = self.queue
        let repeater = RepeatDriver(hub: hub, queue: queue)
        hub.onRepeatArmed = { due in repeater.armed(due) }
        hardware = HardwareInput(hub: hub, mouse: mouse, queue: queue)
        reloadProfiles()
        let args = ProcessInfo.processInfo.arguments
        logging = args.contains("-input-log")
        if logging {
            let logQueue = self.logQueue
            hub.logger = { line in
                logQueue.async {
                    DiagnosticReport.log("input: " + line)
                    FileHandle.standardError.write(Data(("[input] input: " + line + "\n").utf8))
                }
            }
        }
        let center = NotificationCenter.default
        // Leaving the foreground, a call, Control Centre, the app switcher: nothing stays down.
        observers.append(center.addObserver(forName: UIApplication.willResignActiveNotification, object: nil, queue: .main) { _ in
            MainActor.assumeIsolated { InputSystem.shared.focusLost("the app resigned active") }
        })
        observers.append(center.addObserver(forName: UIApplication.didEnterBackgroundNotification, object: nil, queue: .main) { _ in
            MainActor.assumeIsolated { InputSystem.shared.focusLost("the app went to the background") }
        })
    }

    nonisolated private static func argument(_ name: String) -> String? {
        ProcessInfo.processInfo.arguments.first { $0.hasPrefix("-\(name)=") }.map { String($0.dropFirst(name.count + 2)) }
    }

    func log(_ s: String) {
        let logQueue = self.logQueue
        logQueue.async {
            DiagnosticReport.log(s)
            FileHandle.standardError.write(Data(("[input] " + s + "\n").utf8))     // Mac runs (Catalyst) read stderr
        }
    }

    // MARK: session

    /// Called when a run is about to start (WineSession.begin), before Wine: the gamepad block
    /// goes into the environment, the program's profile is chosen, the devices are watched.
    func sessionWillStart(bottleID: UUID?, programPath: String?, title: String?) {
        wi_input_publish_gamepads()
        programKey = bottleID.flatMap { b in programPath.map { ProfileStorage.assignmentKey(bottle: b.uuidString, program: $0) } }
        programTitle = title
        endedHandled = false
        reloadProfiles()
        var chosen: InputProfile?
        var why = "default"
        if let name = Self.argument("input-profile") {
            chosen = profile(named: name)
            why = chosen == nil ? "-input-profile=\(name) unknown, default" : "-input-profile"
        }
        if chosen == nil, let key = programKey, let id = assignments[key] {
            chosen = profiles.first { $0.id == id }
            why = "assigned to this program"
        }
        if chosen == nil, let path = programPath, let key = BuiltinProfiles.key(forProgram: path) {
            chosen = profiles.first { $0.builtin == key }
            why = "ready-made for this program"
        }
        if chosen == nil {
            let id = UUID(uuidString: UserDefaults.standard.string(forKey: "WiniOS.DefaultProfile") ?? "")
            chosen = profiles.first { $0.id == id } ?? profiles.first { $0.builtin == "mouse-only" }
        }
        activeProfileID = chosen?.id
        if Self.argument("input-touch-controls") == "off" { settings.showTouchControls = false }
        log("input: session \(title ?? "?"), profile \(chosen?.name ?? "none") (\(why)), gamepad block published")
        hardware.start()
        if let text = Self.argument("input-script") {
            var errors: [String] = []
            script = InputScript.parse(text, errors: &errors)
            log("input: script with \(script.count) steps\(errors.isEmpty ? "" : ", not understood: \(errors.joined(separator: " | "))")")
        }
        if let mode = Self.argument("input-capture").flatMap(CaptureMode.init(rawValue:)) { settings.capture = mode }
    }

    func profile(named name: String) -> InputProfile? {
        profiles.first { $0.name.caseInsensitiveCompare(name) == .orderedSame }
            ?? profiles.first { $0.builtin == name.lowercased() }
            ?? profiles.first { $0.id.uuidString.caseInsensitiveCompare(name) == .orderedSame }
    }

    /// The window lost the keyboard / the app is not in front: release everything.
    func focusLost(_ why: String) {
        let held = hub.downTargets
        hub.releaseEverything()
        hardware.focusLost()
        if !held.isEmpty || logging { log("input: released \(held.count) held (\(why))") }
    }

    /// -ui-show=desktop-demo (DEBUG): the desktop cover without Wine; the overlay, the hub and
    /// -input-script run as in a real session (the driver calls fail, the -input-log lines show
    /// what the hub sent).
    private var demo: Bool {
        #if DEBUG
        ProcessInfo.processInfo.arguments.contains { $0.hasPrefix("-ui-show=desktop-demo") }
        #else
        false
        #endif
    }

    /// Called every frame by the overlay while the desktop is up.
    func tick() {
        if demo, activeProfileID == nil, WineSession.shared.state == .running {
            sessionWillStart(bottleID: nil, programPath: nil, title: "Demo")
        }
        let running = wi_display_running() || (demo && WineSession.shared.state == .running)
        if running {
            mouse.setDesktop(wi_display_size())
            if wi_input_cursor_take_changed() || cursorState.serial == 0 { readCursor() }
        }
        if WineSession.shared.state == .ended, !endedHandled {
            endedHandled = true
            focusLost("the Windows program ended")
        }
        runScript(running: running)
    }

    private func readCursor() {
        let c = wi_input_cursor_state()
        guard c.known, c.serial != cursorState.serial || !cursorState.known else { return }
        let old = cursorState
        cursorState = c
        if logging || old.visible != c.visible || old.clipped != c.clipped {
            log(String(format: "input: cursor %@%@", c.visible ? "visible" : "hidden",
                       c.clipped ? String(format: ", clipped to %d,%d-%d,%d", c.clip_left, c.clip_top, c.clip_right, c.clip_bottom) : ""))
        }
        updateCapture()
    }

    func updateCapture() {
        let size = wi_display_size()
        let c = cursorState
        let captured = CapturePolicy.captured(mode: settings.capture, cursorVisible: c.visible, clipped: c.clipped,
                                              clip: (Int(c.clip_left), Int(c.clip_top), Int(c.clip_right), Int(c.clip_bottom)),
                                              desktop: (Int(size.width), Int(size.height)))
        mouse.setCaptured(captured)
        if captured != mouseCaptured {
            mouseCaptured = captured
            PointerLock.set(captured)
            log("input: mouse \(captured ? "captured (relative motion)" : "released (absolute pointer)") [\(settings.capture.rawValue)]")
        }
    }

    // MARK: entry points of the M3 paths (desktop touches, the text keyboard, -wine-key)

    /// Whether a touch on the desktop moves the Windows mouse: not the clicks iPadOS turns
    /// into touches while a GCMouse delivers the same clicks, and not when the profile says
    /// touches outside its controls do nothing.
    func acceptsDesktopTouch(_ touch: UITouch) -> Bool {
        if touch.type == .indirectPointer, HardwareInput.mouseConnected { return false }
        if settings.showTouchControls, activeProfile?.touchMouse == TouchMouseMode.none, touch.type == .direct { return false }
        return true
    }

    /// A pointer event of the desktop view (desktop pixels, WINIOS_POINTER_* flags).
    func desktopPointer(x: Int32, y: Int32, flags: Int32, wheel: Int32) {
        let source = InputSource.touch("desktop")
        if flags & WINIOS_POINTER_MOVE != 0 { hub.moveMouseTo(x: Int(x), y: Int(y)) }
        let buttons: [(Int32, Int32, MouseButton)] = [(WINIOS_POINTER_LEFT_DOWN, WINIOS_POINTER_LEFT_UP, .left),
                                                      (WINIOS_POINTER_RIGHT_DOWN, WINIOS_POINTER_RIGHT_UP, .right),
                                                      (WINIOS_POINTER_MIDDLE_DOWN, WINIOS_POINTER_MIDDLE_UP, .middle)]
        for (down, up, b) in buttons {
            if flags & down != 0 { hub.press(.mouse(b), source: source) }
            if flags & up != 0 { hub.release(.mouse(b), source: source) }
        }
        if flags & WINIOS_POINTER_WHEEL != 0 { hub.wheel(dy: Int(wheel)) }
    }

    /// A key event in the driver's format (scan code + WINIOS_KEY_* flags) from one of the M3
    /// paths: the text keyboard and its key bar, UIPress, -wine-key, Close Window.
    func driverKey(_ code: UInt32, flags: UInt32, source: InputSource) {
        if flags & UInt32(WINIOS_KEY_UNICODE) != 0 {
            if flags & UInt32(WINIOS_KEY_UP) == 0, let scalar = Unicode.Scalar(code) { hub.text(String(Character(scalar))) }
            return
        }
        guard let key = PCKeyTable.key(scan: code, extended: flags & UInt32(WINIOS_KEY_EXTENDED) != 0) else {
            // not in the table: straight through, as before the hub
            wi_display_key(code, flags)
            return
        }
        if flags & UInt32(WINIOS_KEY_UP) != 0 { hub.release(key, source: source) } else { hub.press(key, source: source) }
    }

    // MARK: profiles

    func reloadProfiles() {
        profiles = storage.loadAll()
        assignments = storage.loadAssignments()
        if activeProfileID != nil, activeProfile == nil { activeProfileID = profiles.first?.id }
    }

    func save(_ p: InputProfile) {
        do { try storage.save(p) } catch { log("input: saving profile \(p.name) failed: \(error)") }
        if let i = profiles.firstIndex(where: { $0.id == p.id }) { profiles[i] = p } else { profiles.append(p) }
        if p.id == activeProfileID { hub.releaseAll { $0.kind == .touch } }
    }

    func delete(_ p: InputProfile) {
        storage.delete(p.id)
        reloadProfiles()
        if activeProfileID == p.id { activeProfileID = profiles.first?.id }
    }

    /// A built-in profile back to how it ships.
    func reset(_ p: InputProfile) -> InputProfile? {
        guard let key = p.builtin, let fresh = BuiltinProfiles.make(key) else { return nil }
        storage.delete(p.id)
        reloadProfiles()
        return fresh
    }

    func importProfile(_ data: Data) throws -> (InputProfile, [String]) {
        var notes: [String] = []
        var p = try ProfileCodec.decode(data, notes: &notes)
        if profiles.contains(where: { $0.id == p.id }) && p.builtin == nil {
            p.id = UUID()
            notes.append("a profile with that id exists: imported as a copy")
        }
        if p.builtin != nil && !BuiltinProfiles.ids.values.contains(p.id) { p.builtin = nil }
        save(p)
        return (p, notes)
    }

    func assign(_ profileID: UUID?, toProgram key: String) {
        assignments[key] = profileID
        storage.saveAssignments(assignments)
    }

    var defaultProfileID: UUID? {
        get { UUID(uuidString: UserDefaults.standard.string(forKey: "WiniOS.DefaultProfile") ?? "") }
        set { UserDefaults.standard.set(newValue?.uuidString, forKey: "WiniOS.DefaultProfile") }
    }

    // MARK: device list (settings screen)

    func devicesChanged(controllers: [String], keyboard: String?, mouse: String?) {
        connectedControllers = controllers
        hardwareKeyboardName = keyboard
        hardwareMouseName = mouse
    }

    // MARK: script

    @ObservationIgnored weak var overlay: InputOverlayView?

    private func runScript(running: Bool) {
        guard !script.isEmpty else { return }
        if scriptStart == nil {
            guard running else { return }
            scriptStart = Date()
            log("input: script starts")
        }
        let elapsed = Date().timeIntervalSince(scriptStart!)
        while let next = script.first, next.time <= elapsed {
            script.removeFirst()
            perform(next.action)
        }
    }

    func perform(_ action: InputScriptAction) {
        log("input: script \(action)")
        func pressRelease(_ p: Press, down: () -> Void, up: @escaping () -> Void) {
            switch p {
            case .down: down()
            case .up: up()
            case .tap:
                down()
                DispatchQueue.main.asyncAfter(deadline: .now() + 0.1) { up() }
            }
        }
        let hub = self.hub
        switch action {
        case .stick(let n, let degrees, let amount):
            let o = InputScript.offset(degrees: degrees, amount: amount)
            if overlay?.scriptStick(n, x: o.x, y: o.y) != true { log("input: script: no joystick \(n) in the profile") }
        case .stickRelease(let n):
            _ = overlay?.scriptStick(n, x: nil, y: nil)
        case .button(let name, let p):
            guard let overlay else { return }
            pressRelease(p, down: { if !overlay.scriptButton(name, down: true) { self.log("input: script: no button \(name)") } },
                         up: { _ = overlay.scriptButton(name, down: false) })
        case .oskVisible(let shown):
            pcKeyboardShown = shown
        case .osk(let key, let p):
            pressRelease(p, down: { hub.press(key, source: .pcKeyboard) }, up: { hub.release(key, source: .pcKeyboard) })
        case .key(let key, let p):
            let hw = hardware!
            pressRelease(p, down: { hw.keyboardKey(key, down: true) }, up: { hw.keyboardKey(key, down: false) })
        case .mouseMove(let dx, let dy):
            hardware.mouseMoved(dx: dx, dy: dy)
        case .mouseButton(let b, let p):
            let hw = hardware!
            pressRelease(p, down: { hw.mouseButton(b, down: true) }, up: { hw.mouseButton(b, down: false) })
        case .wheel(let dy, let dx):
            hardware.mouseScroll(dx: dx * 10, dy: dy * 10)
        case .padConnect(let n, let on):
            if on { hardware.connectVirtual(n) } else { hardware.disconnectVirtual(n) }
        case .padButton(let n, let element, let p):
            let hw = hardware!
            pressRelease(p, down: { hw.virtualButton(n, element, down: true) }, up: { hw.virtualButton(n, element, down: false) })
        case .padAxis(let n, let axis, let value):
            hardware.virtualAxis(n, axis, value)
        case .profile(let name):
            if let p = profile(named: name) { activeProfileID = p.id } else { log("input: script: no profile \(name)") }
        case .focus(let back):
            if !back { focusLost("script focus:lost") } else { log("input: focus back") }
        case .capture(let mode):
            settings.capture = CaptureMode(rawValue: mode) ?? .auto
        case .log(let text):
            log("input: mark \(text)")
        }
    }
}
