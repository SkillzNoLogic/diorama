import Foundation

// A physical controller (GameController framework) -> a virtual XInput controller and / or
// keys and mouse through the hub. The app reads the controller into a ControllerSnapshot;
// ControllerMapper turns it into what the hub needs. No UIKit; tests/input runs it.

/// Everything an extended gamepad has, as plain values. Sticks -1...1 with up / right
/// positive (as GCControllerDirectionPad reports them), triggers 0...1.
struct ControllerSnapshot: Equatable {
    var buttons: Set<ControllerElement> = []
    var lx = 0.0, ly = 0.0, rx = 0.0, ry = 0.0
    var lt = 0.0, rt = 0.0
}

/// The physical controls, named as on an Xbox controller (A = bottom face button, which is
/// Cross on a PlayStation controller and B on a Nintendo layout).
enum ControllerElement: String, Codable, CaseIterable {
    case a, b, x, y, lb, rb, lt, rt, l3, r3, menu, options, home, up, down, left, right

    var label: String {
        switch self {
        case .a: "A / Cross"
        case .b: "B / Circle"
        case .x: "X / Square"
        case .y: "Y / Triangle"
        case .lb: "LB / L1"
        case .rb: "RB / R1"
        case .lt: "LT / L2"
        case .rt: "RT / R2"
        case .l3: "Left stick click"
        case .r3: "Right stick click"
        case .menu: "Menu / Options"
        case .options: "View / Share"
        case .home: "Home / PS"
        case .up: "D-pad up"
        case .down: "D-pad down"
        case .left: "D-pad left"
        case .right: "D-pad right"
        }
    }

    /// The XInput button it is by default.
    var defaultPad: PadButton {
        switch self {
        case .a: .a
        case .b: .b
        case .x: .x
        case .y: .y
        case .lb: .lb
        case .rb: .rb
        case .lt: .lt
        case .rt: .rt
        case .l3: .l3
        case .r3: .r3
        case .menu: .start
        case .options: .back
        case .home: .guide
        case .up: .up
        case .down: .down
        case .left: .left
        case .right: .right
        }
    }
}

/// What a stick of the physical controller does.
enum StickRoute: String, Codable, CaseIterable {
    case leftStick, rightStick, mouse, keys, none
    var label: String {
        switch self {
        case .leftStick: "Left stick"
        case .rightStick: "Right stick"
        case .mouse: "Mouse"
        case .keys: "Keys (8 directions)"
        case .none: "Nothing"
        }
    }
}

struct StickMapping: Equatable, Codable {
    var route: StickRoute
    var deadZone = 0.12
    var sensitivity = 1.0
    var invertY = false
    /// route .keys: the bindings (as a touch joystick's).
    var keys: JoystickBindings = .wasd
    /// route .mouse: desktop pixels per second at full deflection.
    var mouseSpeed = 900.0
}

/// A controller profile: each button either stays an XInput button (possibly another one)
/// or becomes keys / mouse buttons; each stick goes to a stick, the mouse or keys.
struct ControllerMapping: Equatable, Codable {
    var name = "Standard (XInput)"
    /// element -> what it does. Missing: its default XInput button.
    var buttons: [ControllerElement: [InputAction]] = [:]
    var leftStick = StickMapping(route: .leftStick)
    var rightStick = StickMapping(route: .rightStick)
    var triggerDeadZone = 0.05
    /// A trigger mapped to a key or button counts as pressed from here on.
    var triggerThreshold = 0.35
    var rumble = true

    func actions(for e: ControllerElement) -> [InputAction] { buttons[e] ?? [.pad(e.defaultPad)] }

    static let standard = ControllerMapping()

    /// Mouse and keyboard games played with a controller: left stick WASD, right stick mouse,
    /// triggers mouse buttons, face buttons common keys.
    static let keyboardMouse: ControllerMapping = {
        var m = ControllerMapping(name: "Keyboard and mouse")
        m.leftStick = StickMapping(route: .keys)
        m.rightStick = StickMapping(route: .mouse)
        m.buttons = [
            .a: [.key(PCKey("Space"))], .b: [.key(PCKey("LeftCtrl"))], .x: [.key(PCKey("R"))], .y: [.key(PCKey("E"))],
            .lb: [.key(PCKey("Q"))], .rb: [.key(PCKey("F"))], .lt: [.mouse(.right)], .rt: [.mouse(.left)],
            .l3: [.key(PCKey("LeftShift"))], .r3: [.key(PCKey("V"))], .menu: [.key(PCKey("Escape"))],
            .options: [.key(PCKey("Tab"))], .home: [],
            .up: [.key(PCKey("D1"))], .right: [.key(PCKey("D2"))], .down: [.key(PCKey("D3"))], .left: [.key(PCKey("D4"))],
        ]
        return m
    }()

    enum CodingKeys: String, CodingKey { case name, buttons, leftStick, rightStick, triggerDeadZone, triggerThreshold, rumble }

    init(name: String = "Standard (XInput)") { self.name = name }

    init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        name = try c.decodeIfPresent(String.self, forKey: .name) ?? "Controller"
        let raw = try c.decodeIfPresent([String: [InputAction]].self, forKey: .buttons) ?? [:]
        for (k, v) in raw { if let e = ControllerElement(rawValue: k) { buttons[e] = v } }
        leftStick = try c.decodeIfPresent(StickMapping.self, forKey: .leftStick) ?? StickMapping(route: .leftStick)
        rightStick = try c.decodeIfPresent(StickMapping.self, forKey: .rightStick) ?? StickMapping(route: .rightStick)
        triggerDeadZone = try c.decodeIfPresent(Double.self, forKey: .triggerDeadZone) ?? 0.05
        triggerThreshold = try c.decodeIfPresent(Double.self, forKey: .triggerThreshold) ?? 0.35
        rumble = try c.decodeIfPresent(Bool.self, forKey: .rumble) ?? true
    }

    func encode(to encoder: Encoder) throws {
        var c = encoder.container(keyedBy: CodingKeys.self)
        try c.encode(name, forKey: .name)
        try c.encode(Dictionary(uniqueKeysWithValues: buttons.map { ($0.key.rawValue, $0.value) }), forKey: .buttons)
        try c.encode(leftStick, forKey: .leftStick)
        try c.encode(rightStick, forKey: .rightStick)
        try c.encode(triggerDeadZone, forKey: .triggerDeadZone)
        try c.encode(triggerThreshold, forKey: .triggerThreshold)
        try c.encode(rumble, forKey: .rumble)
    }
}

/// Per controller: snapshot in, hub calls out. Keeps the stick trackers (key routes) between
/// snapshots.
struct ControllerMapper {
    var mapping: ControllerMapping
    var slot: Int
    private var leftTracker = JoystickTracker()
    private var rightTracker = JoystickTracker()

    init(mapping: ControllerMapping, slot: Int) {
        self.mapping = mapping
        self.slot = slot
    }

    struct Result: Equatable {
        var held: [InputTarget] = []         // buttons, keys, mouse buttons to hold now
        var analog = PadAnalog()             // virtual controller sticks / triggers
        var mouseVelocity = (x: 0.0, y: 0.0) // desktop pixels per second (y down-positive)

        static func == (a: Result, b: Result) -> Bool {
            a.held == b.held && a.analog == b.analog && a.mouseVelocity == b.mouseVelocity
        }
    }

    mutating func map(_ s: ControllerSnapshot) -> Result {
        var r = Result()
        func hold(_ actions: [InputAction]) {
            for a in actions {
                let t = InputTarget(a, padSlot: slot)
                if !r.held.contains(t) { r.held.append(t) }
            }
        }
        for e in ControllerElement.allCases {
            let actions = mapping.actions(for: e)
            switch e {
            case .lt, .rt:
                let v = e == .lt ? s.lt : s.rt
                let value = v < mapping.triggerDeadZone ? 0 : v
                // A trigger left as a trigger is analogue; bound to anything else it is a button.
                if actions == [.pad(e == .lt ? .lt : .rt)] {
                    if e == .lt { r.analog.lt = value } else { r.analog.rt = value }
                } else if value >= mapping.triggerThreshold {
                    hold(actions)
                }
            default:
                if s.buttons.contains(e) { hold(actions) }
            }
        }
        hold(route(mapping.leftStick, x: s.lx, y: s.ly, tracker: &leftTracker, into: &r))
        hold(route(mapping.rightStick, x: s.rx, y: s.ry, tracker: &rightTracker, into: &r))
        return r
    }

    /// Returns the actions a stick routed to keys holds.
    private func route(_ m: StickMapping, x: Double, y: Double, tracker: inout JoystickTracker,
                       into r: inout Result) -> [InputAction] {
        let y = m.invertY ? -y : y
        switch m.route {
        case .leftStick, .rightStick:
            let v = AnalogShaper.shape(x: x, y: y, deadZone: m.deadZone, sensitivity: m.sensitivity)
            if m.route == .leftStick {
                if hypot(v.x, v.y) > hypot(r.analog.lx, r.analog.ly) { r.analog.lx = v.x; r.analog.ly = v.y }
            } else if hypot(v.x, v.y) > hypot(r.analog.rx, r.analog.ry) {
                r.analog.rx = v.x; r.analog.ry = v.y
            }
        case .mouse:
            let v = AnalogShaper.shape(x: x, y: y, deadZone: m.deadZone, sensitivity: m.sensitivity)
            // a gentle curve: fine aiming near the centre, full speed at the rim
            let mag = hypot(v.x, v.y)
            let curved = mag * mag
            if mag > 0 {
                r.mouseVelocity.x += v.x / mag * curved * m.mouseSpeed
                r.mouseVelocity.y += -v.y / mag * curved * m.mouseSpeed
            }
        case .keys:
            tracker.deadZone = max(m.deadZone, 0.3)
            if let d = tracker.update(x: x, y: y) { return m.keys.actions(for: d) }
        case .none:
            break
        }
        return []
    }
}
