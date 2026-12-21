import Foundation
import os

// The one place every input source goes through (touch controls, virtual joysticks, the
// on-screen keyboards, a hardware keyboard and mouse, game controllers, launch-argument
// scripts). Sources say what they hold; the hub counts holders per key / button and sends a
// press when the first one takes it and a release when the last one lets go, so two sources
// holding W do not release it early, and lifting a control, changing the profile, hiding a
// keyboard, a disconnect or the app leaving the foreground releases exactly what that source
// held. The hub also owns key repeat and the virtual controllers (XInput slots), which merge
// what a physical controller and the touch controls contribute.
//
// Threading: every entry point takes one lock and emits to the sink under it, so output keeps
// the order of the input. The sink must not block (the Wine driver's entry points write to a
// pipe). Nothing here needs UIKit: tests/input runs it on the Mac.

enum MouseButton: String, Codable, CaseIterable {
    case left, right, middle, x1, x2

    var label: String {
        switch self {
        case .left: "Left click"
        case .right: "Right click"
        case .middle: "Middle click"
        case .x1: "Back (X1)"
        case .x2: "Forward (X2)"
        }
    }
}

/// The buttons of an XInput controller (the bit values of XINPUT_GAMEPAD_*), plus the two
/// triggers as digital pulls for bindings.
enum PadButton: String, Codable, CaseIterable {
    case a, b, x, y, lb, rb, lt, rt, back, start, guide, l3, r3, up, down, left, right

    var bit: UInt16 {
        switch self {
        case .up: 0x0001
        case .down: 0x0002
        case .left: 0x0004
        case .right: 0x0008
        case .start: 0x0010
        case .back: 0x0020
        case .l3: 0x0040
        case .r3: 0x0080
        case .lb: 0x0100
        case .rb: 0x0200
        case .guide: 0x0400
        case .a: 0x1000
        case .b: 0x2000
        case .x: 0x4000
        case .y: 0x8000
        case .lt, .rt: 0
        }
    }

    var label: String {
        switch self {
        case .a: "A"
        case .b: "B"
        case .x: "X"
        case .y: "Y"
        case .lb: "LB"
        case .rb: "RB"
        case .lt: "LT"
        case .rt: "RT"
        case .back: "View"
        case .start: "Menu"
        case .guide: "Guide"
        case .l3: "L3"
        case .r3: "R3"
        case .up: "D-pad ↑"
        case .down: "D-pad ↓"
        case .left: "D-pad ←"
        case .right: "D-pad →"
        }
    }
}

enum PadStick: String, Codable, CaseIterable { case left, right }

/// What one binding does: a PC key, a mouse button or a controller button. In JSON it is a
/// string: "key:W", "mouse:left", "pad:a".
enum InputAction: Hashable, Codable, CustomStringConvertible {
    case key(PCKey)
    case mouse(MouseButton)
    case pad(PadButton)

    var description: String {
        switch self {
        case .key(let k): "key:\(k.id)"
        case .mouse(let b): "mouse:\(b.rawValue)"
        case .pad(let p): "pad:\(p.rawValue)"
        }
    }

    var label: String {
        switch self {
        case .key(let k): k.label
        case .mouse(let b): b.label
        case .pad(let p): p.label
        }
    }

    init?(string: String) {
        let parts = string.split(separator: ":", maxSplits: 1).map(String.init)
        guard parts.count == 2 else { return nil }
        switch parts[0].lowercased() {
        case "key":
            guard let k = PCKeyTable.key(named: parts[1]) else { return nil }
            self = .key(k)
        case "mouse":
            guard let b = MouseButton(rawValue: parts[1].lowercased()) else { return nil }
            self = .mouse(b)
        case "pad":
            guard let p = PadButton(rawValue: parts[1].lowercased()) else { return nil }
            self = .pad(p)
        default: return nil
        }
    }

    init(from decoder: Decoder) throws {
        let s = try decoder.singleValueContainer().decode(String.self)
        guard let a = InputAction(string: s) else {
            throw DecodingError.dataCorrupted(.init(codingPath: decoder.codingPath, debugDescription: "unknown action \"\(s)\""))
        }
        self = a
    }

    func encode(to encoder: Encoder) throws {
        var c = encoder.singleValueContainer()
        try c.encode(description)
    }

    var isModifierKey: Bool { if case .key(let k) = self { return k.info?.isModifier ?? false } else { return false } }
}

/// A held thing the hub counts: a key, a mouse button, a button of a virtual controller.
enum InputTarget: Hashable, CustomStringConvertible {
    case key(PCKey)
    case mouse(MouseButton)
    case pad(Int, PadButton)

    init(_ action: InputAction, padSlot: Int) {
        switch action {
        case .key(let k): self = .key(k)
        case .mouse(let b): self = .mouse(b)
        case .pad(let p): self = .pad(padSlot, p)
        }
    }

    var description: String {
        switch self {
        case .key(let k): "key \(k.id)"
        case .mouse(let b): "mouse \(b.rawValue)"
        case .pad(let s, let p): "pad\(s) \(p.rawValue)"
        }
    }
}

/// Who holds something. `kind` groups sources for bulk releases (all touch controls when the
/// profile changes); `id` tells two of a kind apart (control id, controller number).
struct InputSource: Hashable, CustomStringConvertible {
    enum Kind: String { case touch, pcKeyboard, textKeyboard, hardwareKeyboard, mouse, controller, script, system }
    var kind: Kind
    var id: String = ""

    static func touch(_ id: String) -> InputSource { InputSource(kind: .touch, id: id) }
    static func controller(_ n: Int) -> InputSource { InputSource(kind: .controller, id: String(n)) }
    static let pcKeyboard = InputSource(kind: .pcKeyboard)
    static let textKeyboard = InputSource(kind: .textKeyboard)
    static let hardwareKeyboard = InputSource(kind: .hardwareKeyboard)
    static let mouse = InputSource(kind: .mouse)
    static let script = InputSource(kind: .script)
    static let system = InputSource(kind: .system)

    var description: String { id.isEmpty ? kind.rawValue : "\(kind.rawValue):\(id)" }
}

/// The state of one virtual XInput controller.
struct GamepadState: Equatable {
    var connected = false
    var buttons: UInt16 = 0
    var leftTrigger: UInt8 = 0
    var rightTrigger: UInt8 = 0
    var lx: Int16 = 0, ly: Int16 = 0, rx: Int16 = 0, ry: Int16 = 0

    /// -1...1 -> -32768...32767 (up and right positive, as XInput).
    static func axis(_ v: Double) -> Int16 {
        let c = min(max(v, -1), 1)
        return c >= 0 ? Int16((c * 32767).rounded()) : Int16((c * 32768).rounded())
    }
    static func trigger(_ v: Double) -> UInt8 { UInt8((min(max(v, 0), 1) * 255).rounded()) }
}

/// What a source contributes to a virtual controller besides buttons (those are counted
/// targets): sticks -1...1 (up / right positive) and triggers 0...1.
struct PadAnalog: Equatable {
    var lx = 0.0, ly = 0.0, rx = 0.0, ry = 0.0, lt = 0.0, rt = 0.0
}

/// What the hub sends on.
enum InputOutput: Equatable {
    case key(PCKey, down: Bool, isRepeat: Bool)
    case mouseButton(MouseButton, down: Bool)
    case mouseMove(dx: Int, dy: Int)         // relative (raw input deltas)
    case mouseMoveTo(x: Int, y: Int)         // absolute, desktop pixels
    case wheel(dy: Int, dx: Int)             // 120 per notch
    case gamepad(Int, GamepadState)
    case text(String)                        // WM_CHAR, from the text keyboard

    var logLine: String {
        switch self {
        case .key(let k, let down, let rep):
            let i = k.info
            return String(format: "key %@ %@%@ (scan 0x%02x%@ vk 0x%02x)", k.id, down ? "down" : "up", rep ? " repeat" : "",
                          Int(i?.scan ?? 0), i?.extended == true ? " ext" : "", Int(i?.vk ?? 0))
        case .mouseButton(let b, let down): return "mouse \(b.rawValue) \(down ? "down" : "up")"
        case .mouseMove(let dx, let dy): return "mouse move \(dx),\(dy)"
        case .mouseMoveTo(let x, let y): return "mouse to \(x),\(y)"
        case .wheel(let dy, let dx): return "wheel \(dy)\(dx != 0 ? " h \(dx)" : "")"
        case .gamepad(let s, let g):
            return String(format: "pad%d %@ buttons 0x%04x lt %d rt %d l %d,%d r %d,%d", s, g.connected ? "on" : "off",
                          Int(g.buttons), Int(g.leftTrigger), Int(g.rightTrigger), Int(g.lx), Int(g.ly), Int(g.rx), Int(g.ry))
        case .text(let t): return "text \(t.debugDescription)"
        }
    }
}

protocol InputSink: AnyObject {
    func emit(_ output: InputOutput)
}

struct KeyRepeatSettings: Equatable, Codable {
    var enabled = true
    var delay = 0.5           // seconds until the first repeat
    var rate = 30.0           // repeats per second
}

final class InputHub: @unchecked Sendable {
    static let padSlots = 4

    private let lock = OSAllocatedUnfairLock()
    private weak var sink: InputSink?
    /// Every emitted output, as a line (-input-log). Called under the lock: don't call back.
    var logger: ((String) -> Void)?
    /// Monotonic seconds; tests replace it.
    var clock: () -> Double = { ProcessInfo.processInfo.systemUptime }

    // target -> holders and how often each holds it
    private var holders: [InputTarget: [InputSource: Int]] = [:]
    // the targets in the order each source last set or pressed them (for setHeld)
    private var heldBy: [InputSource: [InputTarget]] = [:]
    private var analog: [Int: [InputSource: PadAnalog]] = [:]
    private var padOwners: [Int: Set<InputSource>] = [:]
    private var pads = [GamepadState](repeating: GamepadState(), count: InputHub.padSlots)
    private var mouseResidual = (x: 0.0, y: 0.0)

    private(set) var repeatSettings = KeyRepeatSettings()
    private var repeatKey: PCKey?
    private var repeatDue = 0.0
    /// Told when a repeat is armed (the app schedules tick() then). Not under the lock.
    var onRepeatArmed: ((Double) -> Void)?

    init(sink: InputSink? = nil) { self.sink = sink }

    func setSink(_ sink: InputSink?) { lock.withLockUnchecked { self.sink = sink } }

    func setRepeat(_ settings: KeyRepeatSettings) {
        lock.withLockUnchecked {
            repeatSettings = settings
            if !settings.enabled { repeatKey = nil }
        }
    }

    // MARK: output

    private func send(_ o: InputOutput) {   // under the lock
        logger?(o.logLine)
        sink?.emit(o)
    }

    // MARK: digital targets

    /// `source` takes `target`. Returns true if this sent a press (nobody held it before).
    @discardableResult func press(_ target: InputTarget, source: InputSource) -> Bool {
        var armed: Double?
        let sent: Bool = lock.withLockUnchecked {
            heldBy[source, default: []].append(target)
            let r = take(target, source)
            if r, case .key(let k) = target { armed = armRepeat(k) }
            return r
        }
        if let armed { onRepeatArmed?(armed) }
        return sent
    }

    /// `source` lets go of `target` once. Returns true if this sent a release.
    @discardableResult func release(_ target: InputTarget, source: InputSource) -> Bool {
        lock.withLockUnchecked {
            if var list = heldBy[source], let i = list.lastIndex(of: target) {
                list.remove(at: i)
                heldBy[source] = list.isEmpty ? nil : list
            }
            return drop(target, source)
        }
    }

    func press(_ key: PCKey, source: InputSource) { press(.key(key), source: source) }
    func release(_ key: PCKey, source: InputSource) { release(.key(key), source: source) }

    /// `source` now holds exactly `targets` (a touch control's keys, a joystick direction).
    /// New ones are pressed in the given order (modifiers first if listed first), ones no
    /// longer held are released in reverse order.
    func setHeld(_ targets: [InputTarget], source: InputSource) {
        var armed: Double?
        lock.withLockUnchecked {
            var unique: [InputTarget] = []
            for t in targets where !unique.contains(t) { unique.append(t) }
            let old = heldBy[source] ?? []
            for t in old.reversed() where !unique.contains(t) { _ = drop(t, source) }
            var kept = old.filter { unique.contains($0) }
            for t in unique where !old.contains(t) {
                kept.append(t)
                if take(t, source), case .key(let k) = t { armed = armRepeat(k) ?? armed }
            }
            heldBy[source] = kept.isEmpty ? nil : kept
        }
        if let armed { onRepeatArmed?(armed) }
    }

    /// Releases everything `source` holds (and its controller contributions).
    func releaseAll(_ source: InputSource) { releaseAll { $0 == source } }

    /// Releases everything held by the sources that match.
    func releaseAll(where match: (InputSource) -> Bool) {
        lock.withLockUnchecked {
            for source in heldBy.keys.filter(match).sorted(by: { $0.description < $1.description }) {
                for t in (heldBy[source] ?? []).reversed() { _ = drop(t, source) }
                heldBy[source] = nil
            }
            // targets pressed with press() and an unbalanced count
            for (t, owners) in holders {
                for s in owners.keys where match(s) {
                    while holders[t]?[s] != nil { _ = drop(t, s) }
                }
            }
            for slot in analog.keys {
                let gone = analog[slot]!.keys.filter(match)
                if gone.isEmpty { continue }
                for s in gone { analog[slot]![s] = nil }
                updatePad(slot)
            }
        }
    }

    /// The app lost the focus, went to the background, the program ended: nothing may stay down.
    func releaseEverything() { releaseAll { _ in true } }

    func isDown(_ target: InputTarget) -> Bool { lock.withLockUnchecked { holders[target] != nil } }
    func holderCount(_ target: InputTarget) -> Int { lock.withLockUnchecked { holders[target]?.values.reduce(0, +) ?? 0 } }
    var downTargets: [InputTarget] { lock.withLockUnchecked { Array(holders.keys) } }

    // under the lock
    private func take(_ t: InputTarget, _ s: InputSource) -> Bool {
        let first = holders[t] == nil
        holders[t, default: [:]][s, default: 0] += 1
        guard first else { return false }
        switch t {
        case .key(let k): send(.key(k, down: true, isRepeat: false))
        case .mouse(let b): send(.mouseButton(b, down: true))
        case .pad(let slot, _): updatePad(slot)
        }
        return true
    }

    // under the lock
    private func drop(_ t: InputTarget, _ s: InputSource) -> Bool {
        guard var owners = holders[t], let n = owners[s] else { return false }
        owners[s] = n > 1 ? n - 1 : nil
        holders[t] = owners.isEmpty ? nil : owners
        guard owners.isEmpty else { return false }
        switch t {
        case .key(let k):
            if repeatKey == k { repeatKey = nil }
            send(.key(k, down: false, isRepeat: false))
        case .mouse(let b): send(.mouseButton(b, down: false))
        case .pad(let slot, _): updatePad(slot)
        }
        return true
    }

    // MARK: key repeat

    // under the lock; the most recently pressed key repeats (not the modifiers), as on Windows
    private func armRepeat(_ k: PCKey) -> Double? {
        guard repeatSettings.enabled, let info = k.info, !info.isModifier, info.group != .modifiers else { return nil }
        repeatKey = k
        repeatDue = clock() + repeatSettings.delay
        return repeatDue
    }

    /// Sends the repeats that are due. Returns when the next one is due, nil if none.
    @discardableResult func tick() -> Double? {
        lock.withLockUnchecked {
            guard let k = repeatKey, holders[.key(k)] != nil else { repeatKey = nil; return nil }
            let now = clock()
            let interval = 1 / max(repeatSettings.rate, 1)
            var sent = 0
            while repeatDue <= now, sent < 4 {     // never a burst after a stall
                send(.key(k, down: true, isRepeat: true))
                repeatDue += interval
                sent += 1
            }
            if repeatDue <= now { repeatDue = now + interval }
            return repeatDue
        }
    }

    // MARK: mouse motion

    /// Relative motion in desktop pixels; fractions are carried to the next call.
    func moveMouse(dx: Double, dy: Double) {
        lock.withLockUnchecked {
            mouseResidual.x += dx
            mouseResidual.y += dy
            let ix = Int(mouseResidual.x.rounded(.towardZero)), iy = Int(mouseResidual.y.rounded(.towardZero))
            guard ix != 0 || iy != 0 else { return }
            mouseResidual.x -= Double(ix)
            mouseResidual.y -= Double(iy)
            send(.mouseMove(dx: ix, dy: iy))
        }
    }

    func moveMouseTo(x: Int, y: Int) { lock.withLockUnchecked { send(.mouseMoveTo(x: x, y: y)) } }

    /// Wheel in 120ths of a notch (> 0 away from the user / to the right).
    func wheel(dy: Int, dx: Int = 0) {
        guard dy != 0 || dx != 0 else { return }
        lock.withLockUnchecked { send(.wheel(dy: dy, dx: dx)) }
    }

    /// Text for the focus window (characters a PC keyboard has no key for).
    func text(_ s: String) { lock.withLockUnchecked { send(.text(s)) } }

    // MARK: virtual controllers

    /// `source` (a physical controller, a touch profile with gamepad controls) uses `slot`;
    /// the slot is connected while it has at least one user.
    func attachPad(_ slot: Int, source: InputSource) {
        guard slot >= 0, slot < Self.padSlots else { return }
        lock.withLockUnchecked {
            padOwners[slot, default: []].insert(source)
            updatePad(slot)
        }
    }

    func detachPad(_ slot: Int, source: InputSource) {
        guard slot >= 0, slot < Self.padSlots else { return }
        lock.withLockUnchecked {
            padOwners[slot]?.remove(source)
            analog[slot]?[source] = nil
            for (t, owners) in holders {
                if case .pad(let s, _) = t, s == slot, owners[source] != nil {
                    while holders[t]?[source] != nil { _ = drop(t, source) }
                }
            }
            if var list = heldBy[source] {
                list.removeAll { if case .pad(let s, _) = $0 { return s == slot } else { return false } }
                heldBy[source] = list.isEmpty ? nil : list
            }
            updatePad(slot)
        }
    }

    func setPadAnalog(_ slot: Int, source: InputSource, _ value: PadAnalog) {
        guard slot >= 0, slot < Self.padSlots else { return }
        lock.withLockUnchecked {
            if analog[slot]?[source] == value { return }
            analog[slot, default: [:]][source] = value
            updatePad(slot)
        }
    }

    func padState(_ slot: Int) -> GamepadState { lock.withLockUnchecked { pads[slot] } }
    func padIsAttached(_ slot: Int) -> Bool { lock.withLockUnchecked { !(padOwners[slot]?.isEmpty ?? true) } }

    // under the lock: merge buttons (any holder) and analog values (the largest deflection wins)
    private func updatePad(_ slot: Int) {
        var g = GamepadState()
        g.connected = !(padOwners[slot]?.isEmpty ?? true)
        var lt = 0.0, rt = 0.0
        if g.connected {
            for t in holders.keys {
                guard case .pad(let s, let b) = t, s == slot else { continue }
                g.buttons |= b.bit
                if b == .lt { lt = 1 }
                if b == .rt { rt = 1 }
            }
            var lx = 0.0, ly = 0.0, rx = 0.0, ry = 0.0
            for a in (analog[slot] ?? [:]).values {
                if hypot(a.lx, a.ly) > hypot(lx, ly) { lx = a.lx; ly = a.ly }
                if hypot(a.rx, a.ry) > hypot(rx, ry) { rx = a.rx; ry = a.ry }
                lt = max(lt, a.lt)
                rt = max(rt, a.rt)
            }
            g.lx = GamepadState.axis(lx); g.ly = GamepadState.axis(ly)
            g.rx = GamepadState.axis(rx); g.ry = GamepadState.axis(ry)
            g.leftTrigger = GamepadState.trigger(lt)
            g.rightTrigger = GamepadState.trigger(rt)
        }
        guard g != pads[slot] else { return }
        pads[slot] = g
        send(.gamepad(slot, g))
    }
}
