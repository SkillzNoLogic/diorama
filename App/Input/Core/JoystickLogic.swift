import Foundation

// A virtual joystick: where the thumb is -> which of the 8 directions is active (with
// hysteresis so the direction does not flicker at a sector border) -> which keys / buttons
// that holds. Analogue mode gives a stick value instead. No UIKit; tests/input runs it.

/// The 8 directions, clockwise from up. Raw values are the indices into the bindings.
enum StickDirection: Int, CaseIterable, Codable {
    case up, upRight, right, downRight, down, downLeft, left, upLeft

    var isDiagonal: Bool { rawValue % 2 == 1 }
    /// The two cardinal neighbours of a diagonal (up-right -> up, right).
    var neighbours: (StickDirection, StickDirection) {
        (StickDirection(rawValue: (rawValue + 7) % 8)!, StickDirection(rawValue: (rawValue + 1) % 8)!)
    }
    /// Centre angle, degrees clockwise from up.
    var angle: Double { Double(rawValue) * 45 }

    var label: String {
        switch self {
        case .up: "Up"
        case .upRight: "Up-right"
        case .right: "Right"
        case .downRight: "Down-right"
        case .down: "Down"
        case .downLeft: "Down-left"
        case .left: "Left"
        case .upLeft: "Up-left"
        }
    }

    var arrow: String { ["↑", "↗", "→", "↘", "↓", "↙", "←", "↖"][rawValue] }

    /// Names for -input-script and logs.
    var name: String { ["up", "upright", "right", "downright", "down", "downleft", "left", "upleft"][rawValue] }
}

enum JoystickMode: String, Codable, CaseIterable {
    case fourWay = "4-way", eightWay = "8-way", analog

    var label: String {
        switch self {
        case .fourWay: "4 directions"
        case .eightWay: "8 directions"
        case .analog: "Analogue"
        }
    }
}

/// What an analogue joystick drives.
enum AnalogTarget: String, Codable, CaseIterable {
    case leftStick, rightStick, mouse

    var label: String {
        switch self {
        case .leftStick: "Controller left stick"
        case .rightStick: "Controller right stick"
        case .mouse: "Mouse"
        }
    }
}

struct DirectionBinding: Equatable, Codable {
    var enabled: Bool
    var actions: [InputAction]
}

/// The 8 bindings of a joystick. Cardinals are on by default; a diagonal that is off (or has
/// nothing bound) holds both neighbours (up-right = W + D).
struct JoystickBindings: Equatable, Codable {
    var directions: [DirectionBinding]   // 8, indexed by StickDirection.rawValue

    init(up: [InputAction], right: [InputAction], down: [InputAction], left: [InputAction]) {
        directions = (0..<8).map { _ in DirectionBinding(enabled: false, actions: []) }
        directions[StickDirection.up.rawValue] = DirectionBinding(enabled: true, actions: up)
        directions[StickDirection.right.rawValue] = DirectionBinding(enabled: true, actions: right)
        directions[StickDirection.down.rawValue] = DirectionBinding(enabled: true, actions: down)
        directions[StickDirection.left.rawValue] = DirectionBinding(enabled: true, actions: left)
    }

    static let wasd = JoystickBindings(up: [.key(PCKey("W"))], right: [.key(PCKey("D"))],
                                       down: [.key(PCKey("S"))], left: [.key(PCKey("A"))])
    static let arrows = JoystickBindings(up: [.key(PCKey("Up"))], right: [.key(PCKey("Right"))],
                                         down: [.key(PCKey("Down"))], left: [.key(PCKey("Left"))])
    static let dpad = JoystickBindings(up: [.pad(.up)], right: [.pad(.right)], down: [.pad(.down)], left: [.pad(.left)])

    subscript(_ d: StickDirection) -> DirectionBinding {
        get { directions[d.rawValue] }
        set { directions[d.rawValue] = newValue }
    }

    /// What direction `d` holds.
    func actions(for d: StickDirection) -> [InputAction] {
        let own = self[d]
        if !d.isDiagonal { return own.enabled ? own.actions : [] }
        if own.enabled, !own.actions.isEmpty { return own.actions }
        let (a, b) = d.neighbours
        var out = actions(for: a)
        for x in actions(for: b) where !out.contains(x) { out.append(x) }
        return out
    }

    mutating func normalise() {
        while directions.count < 8 { directions.append(DirectionBinding(enabled: false, actions: [])) }
        if directions.count > 8 { directions = Array(directions.prefix(8)) }
    }
}

/// Thumb position -> direction, with a dead zone and angle hysteresis.
struct JoystickTracker {
    var mode: JoystickMode = .eightWay
    /// Fraction of the radius where nothing happens (0...0.9).
    var deadZone = 0.25
    /// How far (degrees) the thumb must go past a sector border before the direction changes.
    var hysteresis = 8.0
    private(set) var direction: StickDirection?

    init(mode: JoystickMode = .eightWay, deadZone: Double = 0.25, hysteresis: Double = 8) {
        self.mode = mode
        self.deadZone = deadZone
        self.hysteresis = hysteresis
    }

    /// Degrees clockwise from up, 0..<360. y is up-positive.
    static func angle(x: Double, y: Double) -> Double {
        var a = atan2(x, y) * 180 / .pi
        if a < 0 { a += 360 }
        return a
    }

    /// Smallest difference between two angles, 0...180.
    static func distance(_ a: Double, _ b: Double) -> Double {
        let d = abs(a - b).truncatingRemainder(dividingBy: 360)
        return d > 180 ? 360 - d : d
    }

    private var sectorWidth: Double { mode == .fourWay ? 90 : 45 }
    private var candidates: [StickDirection] {
        mode == .fourWay ? [.up, .right, .down, .left] : StickDirection.allCases
    }

    /// x, y: thumb offset as a fraction of the radius (length 1 = the rim), y up-positive.
    /// Returns the direction now held (nil = centre).
    @discardableResult mutating func update(x: Double, y: Double) -> StickDirection? {
        let r = hypot(x, y)
        // Centre: leave a little inside the dead zone so a thumb resting at its edge does
        // not toggle.
        let releaseRadius = deadZone * 0.85
        if r < (direction == nil ? deadZone : releaseRadius) || r == 0 {
            direction = nil
            return nil
        }
        let a = Self.angle(x: x, y: y)
        if let d = direction, candidates.contains(d),
           Self.distance(a, d.angle) <= sectorWidth / 2 + hysteresis {
            return d
        }
        direction = candidates.min { Self.distance(a, $0.angle) < Self.distance(a, $1.angle) }
        return direction
    }

    mutating func reset() { direction = nil }
}

/// Analogue stick value from a thumb offset: dead zone removed and rescaled, sensitivity
/// applied (> 1 reaches the rim sooner), clamped to the unit circle. y up-positive.
enum AnalogShaper {
    static func shape(x: Double, y: Double, deadZone: Double, sensitivity: Double) -> (x: Double, y: Double) {
        let r = hypot(x, y)
        guard r > deadZone, r > 0 else { return (0, 0) }
        let scaled = min((r - deadZone) / max(1 - deadZone, 0.01) * max(sensitivity, 0.05), 1)
        return (x / r * scaled, y / r * scaled)
    }
}
