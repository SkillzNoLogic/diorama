import Foundation

// Touch-control profiles: what the Input Builder edits, what the overlay draws, what is
// imported and exported as JSON (format below, docs/m4/input.md section "Profile JSON").
// No UIKit; tests/input runs it.
//
// {
//   "format": "winios-input-profile", "version": 1,
//   "name": "WASD + mouse", "id": "<uuid>",
//   "padSlot": 0,                        // XInput slot for "pad:" bindings and analogue sticks
//   "touchMouse": "pointer",             // touches outside the controls: pointer | none
//   "controls": [
//     { "id": "<uuid>", "kind": "joystick", "x": 0.16, "y": 0.72, "size": 150,
//       "style": { "shape": "circle", "color": "#FFFFFF", "opacity": 0.35, "label": "" },
//       "joystick": { "mode": "8-way", "deadZone": 0.25, "sensitivity": 1, "hysteresis": 8,
//                     "floating": false, "analogTarget": "leftStick",
//                     "directions": [ { "enabled": true, "actions": ["key:W"] }, ... 8 entries,
//                                     clockwise from up ] } },
//     { "kind": "button", ..., "button": { "actions": ["key:LeftCtrl", "key:C"], "toggle": false } },
//     { "kind": "trackpad", ..., "height": 200, "trackpad": { "sensitivity": 1.5, "tapClick": true } }
//   ]
// }
// x, y: centre of the control as a fraction of the screen's width / height (so a profile
// works in portrait and landscape); size (and height): points. Actions: "key:<name>"
// (PCKey ids, docs/m4/input.md), "mouse:left|right|middle|x1|x2", "pad:a|b|x|y|lb|rb|lt|rt|
// back|start|guide|l3|r3|up|down|left|right".

enum ControlShape: String, Codable, CaseIterable {
    case circle, roundedRect, capsule
    var label: String {
        switch self {
        case .circle: "Circle"
        case .roundedRect: "Rounded square"
        case .capsule: "Capsule"
        }
    }
}

struct ControlStyle: Equatable, Codable {
    var shape: ControlShape = .circle
    var color = "#FFFFFF"         // #RRGGBB
    var opacity = 0.35            // 0.05...1
    var label = ""                // empty: the actions' names
}

struct ButtonConfig: Equatable, Codable {
    var actions: [InputAction]
    /// true: one tap holds, the next tap releases.
    var toggle = false
}

struct JoystickConfig: Equatable, Codable {
    var mode: JoystickMode = .eightWay
    var deadZone = 0.25
    /// Analogue gain (also how far the thumb must travel in digital modes: none).
    var sensitivity = 1.0
    var hysteresis = 8.0
    /// true: the stick centres where the thumb lands inside its area.
    var floating = false
    var analogTarget: AnalogTarget = .leftStick
    var bindings: JoystickBindings = .wasd

    enum CodingKeys: String, CodingKey { case mode, deadZone, sensitivity, hysteresis, floating, analogTarget, directions }

    init(mode: JoystickMode = .eightWay, bindings: JoystickBindings = .wasd, analogTarget: AnalogTarget = .leftStick) {
        self.mode = mode
        self.bindings = bindings
        self.analogTarget = analogTarget
    }

    init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        mode = try c.decodeIfPresent(JoystickMode.self, forKey: .mode) ?? .eightWay
        deadZone = try c.decodeIfPresent(Double.self, forKey: .deadZone) ?? 0.25
        sensitivity = try c.decodeIfPresent(Double.self, forKey: .sensitivity) ?? 1
        hysteresis = try c.decodeIfPresent(Double.self, forKey: .hysteresis) ?? 8
        floating = try c.decodeIfPresent(Bool.self, forKey: .floating) ?? false
        analogTarget = try c.decodeIfPresent(AnalogTarget.self, forKey: .analogTarget) ?? .leftStick
        if let d = try c.decodeIfPresent([DirectionBinding].self, forKey: .directions) {
            bindings = JoystickBindings(up: [], right: [], down: [], left: [])
            bindings.directions = d
            bindings.normalise()
        }
    }

    func encode(to encoder: Encoder) throws {
        var c = encoder.container(keyedBy: CodingKeys.self)
        try c.encode(mode, forKey: .mode)
        try c.encode(deadZone, forKey: .deadZone)
        try c.encode(sensitivity, forKey: .sensitivity)
        try c.encode(hysteresis, forKey: .hysteresis)
        try c.encode(floating, forKey: .floating)
        try c.encode(analogTarget, forKey: .analogTarget)
        try c.encode(bindings.directions, forKey: .directions)
    }
}

struct TrackpadConfig: Equatable, Codable {
    /// Desktop pixels per point of finger travel.
    var sensitivity = 1.5
    /// A short tap is a left click.
    var tapClick = true
}

enum ControlKind: String, Codable, CaseIterable {
    case button, joystick, trackpad
    var label: String {
        switch self {
        case .button: "Button"
        case .joystick: "Joystick"
        case .trackpad: "Mouse-look area"
        }
    }
}

struct TouchControl: Identifiable, Equatable, Codable {
    var id = UUID()
    var kind: ControlKind
    var x: Double                 // centre, fraction of the width
    var y: Double                 // centre, fraction of the height
    var size: Double              // points: diameter, or width of a trackpad
    var height: Double?           // points, trackpad only
    var style = ControlStyle()
    var button: ButtonConfig?
    var joystick: JoystickConfig?
    var trackpad: TrackpadConfig?

    static func button(_ actions: [InputAction], x: Double, y: Double, size: Double = 64, label: String = "",
                       toggle: Bool = false, shape: ControlShape = .circle) -> TouchControl {
        var c = TouchControl(kind: .button, x: x, y: y, size: size)
        c.button = ButtonConfig(actions: actions, toggle: toggle)
        c.style.label = label
        c.style.shape = shape
        return c
    }

    static func joystick(_ config: JoystickConfig, x: Double, y: Double, size: Double = 150) -> TouchControl {
        var c = TouchControl(kind: .joystick, x: x, y: y, size: size)
        c.joystick = config
        c.style.opacity = 0.3
        return c
    }

    static func trackpad(x: Double, y: Double, width: Double, height: Double) -> TouchControl {
        var c = TouchControl(kind: .trackpad, x: x, y: y, size: width, height: height)
        c.trackpad = TrackpadConfig()
        c.style.shape = .roundedRect
        c.style.opacity = 0.12
        c.style.label = "Look"
        return c
    }

    /// The label drawn on the control.
    var displayLabel: String {
        if !style.label.isEmpty { return style.label }
        switch kind {
        case .button: return (button?.actions ?? []).map(\.label).joined(separator: "+")
        case .joystick: return ""
        case .trackpad: return "Look"
        }
    }

    /// A copy with a new id, moved a little.
    func duplicated() -> TouchControl {
        var c = self
        c.id = UUID()
        c.x = min(c.x + 0.05, 0.95)
        c.y = min(c.y + 0.05, 0.95)
        return c
    }
}

enum TouchMouseMode: String, Codable, CaseIterable {
    case pointer, none
    var label: String { self == .pointer ? "Tap and drag move the mouse" : "Touches outside controls do nothing" }
}

struct InputProfile: Identifiable, Equatable, Codable {
    static let formatName = "winios-input-profile"
    static let currentVersion = 1

    var format = InputProfile.formatName
    var version = InputProfile.currentVersion
    var id = UUID()
    var name: String
    /// Set for the built-in profiles: "Reset to default" restores that definition.
    var builtin: String?
    var padSlot = 0
    var touchMouse: TouchMouseMode = .pointer
    var controls: [TouchControl] = []
    /// What a physical controller does while this profile is active (nil: the setting in
    /// Settings > Controllers).
    var controller: ControllerMapping?

    /// Every action bound anywhere in the profile.
    var allActions: [InputAction] {
        controls.flatMap { c -> [InputAction] in
            (c.button?.actions ?? []) + (c.joystick?.bindings.directions.flatMap(\.actions) ?? [])
        }
    }

    /// Uses the virtual controller (a pad binding or an analogue stick).
    var usesGamepad: Bool {
        allActions.contains { if case .pad = $0 { return true } else { return false } }
            || controls.contains { $0.joystick?.mode == .analog && $0.joystick?.analogTarget != .mouse }
    }
}

// MARK: built-in profiles

enum BuiltinProfiles {
    static let ids: [String: UUID] = [
        "wasd-mouse": UUID(uuidString: "6A1C0A00-0000-4000-8000-000000000001")!,
        "platformer": UUID(uuidString: "6A1C0A00-0000-4000-8000-000000000002")!,
        "gamepad": UUID(uuidString: "6A1C0A00-0000-4000-8000-000000000003")!,
        "mouse-only": UUID(uuidString: "6A1C0A00-0000-4000-8000-000000000004")!,
        "doom": UUID(uuidString: "6A1C0A00-0000-4000-8000-000000000005")!,
    ]

    static var all: [InputProfile] { ["wasd-mouse", "platformer", "gamepad", "mouse-only", "doom"].compactMap(make) }

    /// Programs that get a built-in profile without being assigned one (the user's assignment
    /// wins). Only Doom for now: its source ports keep the original keyboard layout.
    static let programs: [String: String] = [
        "crispy-doom.exe": "doom", "crispy-doom-truecolor.exe": "doom", "chocolate-doom.exe": "doom", "doom.exe": "doom", "doom2.exe": "doom",
    ]

    /// The built-in profile key for a program path ("C:\\Programs\\doom\\crispy-doom.exe"), if any.
    static func key(forProgram path: String) -> String? {
        let name = path.split(whereSeparator: { $0 == "\\" || $0 == "/" }).last.map { $0.lowercased() } ?? ""
        return programs[name]
    }

    static func make(_ key: String) -> InputProfile? {
        guard let id = ids[key] else { return nil }
        func k(_ s: String) -> InputAction { .key(PCKey(s)) }
        var p: InputProfile
        switch key {
        case "wasd-mouse":
            p = InputProfile(id: id, name: "WASD + mouse")
            p.controls = [
                .joystick(JoystickConfig(mode: .eightWay, bindings: .wasd), x: 0.17, y: 0.72),
                .trackpad(x: 0.66, y: 0.42, width: 220, height: 170),
                .button([.mouse(.left)], x: 0.90, y: 0.80, size: 70, label: "Fire"),
                .button([.mouse(.right)], x: 0.76, y: 0.86, size: 56, label: "Aim"),
                .button([k("Space")], x: 0.90, y: 0.60, size: 56, label: "Jump"),
                .button([k("LeftCtrl")], x: 0.76, y: 0.68, size: 50, label: "Crouch"),
                .button([k("LeftShift")], x: 0.06, y: 0.45, size: 48, label: "Run", toggle: true),
                .button([k("R")], x: 0.62, y: 0.86, size: 46),
                .button([k("E")], x: 0.62, y: 0.72, size: 46),
                .button([k("Escape")], x: 0.06, y: 0.12, size: 40, label: "Esc", shape: .roundedRect),
                .button([k("Tab")], x: 0.16, y: 0.12, size: 40, label: "Tab", shape: .roundedRect),
            ]
        case "platformer":
            p = InputProfile(id: id, name: "Arrows + Z/X/C")
            p.controls = [
                .joystick(JoystickConfig(mode: .eightWay, bindings: .arrows), x: 0.17, y: 0.72),
                .button([k("C")], x: 0.90, y: 0.62, size: 66, label: "C"),
                .button([k("X")], x: 0.78, y: 0.80, size: 66, label: "X"),
                .button([k("Z")], x: 0.90, y: 0.86, size: 58, label: "Z"),
                .button([k("Enter")], x: 0.94, y: 0.12, size: 40, label: "Start", shape: .capsule),
                .button([k("Escape")], x: 0.06, y: 0.12, size: 40, label: "Esc", shape: .roundedRect),
            ]
            p.touchMouse = .none
        case "gamepad":
            p = InputProfile(id: id, name: "Gamepad")
            p.controls = [
                .joystick(JoystickConfig(mode: .analog, bindings: .wasd, analogTarget: .leftStick), x: 0.16, y: 0.70),
                .joystick(JoystickConfig(mode: .analog, bindings: .wasd, analogTarget: .rightStick), x: 0.70, y: 0.78, size: 120),
                .joystick(JoystickConfig(mode: .fourWay, bindings: .dpad), x: 0.32, y: 0.86, size: 100),
                .button([.pad(.a)], x: 0.90, y: 0.80, size: 56, label: "A"),
                .button([.pad(.b)], x: 0.96, y: 0.66, size: 56, label: "B"),
                .button([.pad(.x)], x: 0.84, y: 0.66, size: 56, label: "X"),
                .button([.pad(.y)], x: 0.90, y: 0.52, size: 56, label: "Y"),
                .button([.pad(.lb)], x: 0.08, y: 0.34, size: 48, label: "LB", shape: .capsule),
                .button([.pad(.lt)], x: 0.08, y: 0.20, size: 48, label: "LT", shape: .capsule),
                .button([.pad(.rb)], x: 0.92, y: 0.34, size: 48, label: "RB", shape: .capsule),
                .button([.pad(.rt)], x: 0.92, y: 0.20, size: 48, label: "RT", shape: .capsule),
                .button([.pad(.back)], x: 0.42, y: 0.10, size: 40, label: "View", shape: .capsule),
                .button([.pad(.start)], x: 0.58, y: 0.10, size: 40, label: "Menu", shape: .capsule),
            ]
            p.touchMouse = .none
        case "doom":
            // Doom's keyboard defaults (Crispy/Chocolate Doom): arrows move and turn, Ctrl
            // fires, Space opens doors, "," and "." strafe, Shift runs, 1-7 weapons, Tab map,
            // Esc menu, Enter and Y answer it. Laid out for a landscape screen.
            p = InputProfile(id: id, name: "Doom")
            p.controls = [
                .joystick(JoystickConfig(mode: .eightWay, bindings: .arrows), x: 0.14, y: 0.68, size: 170),
                .button([k("LeftCtrl")], x: 0.89, y: 0.72, size: 86, label: "Fire"),
                .button([k("Space")], x: 0.76, y: 0.86, size: 62, label: "Use"),
                .button([k("Comma")], x: 0.80, y: 0.46, size: 52, label: "◀ Strafe"),
                .button([k("Period")], x: 0.92, y: 0.46, size: 52, label: "Strafe ▶"),
                .button([k("LeftShift")], x: 0.06, y: 0.40, size: 50, label: "Run", toggle: true),
                .button([k("Escape")], x: 0.95, y: 0.10, size: 42, label: "Menu", shape: .roundedRect),
                .button([k("Enter")], x: 0.86, y: 0.10, size: 42, label: "Enter", shape: .roundedRect),
                .button([k("Y")], x: 0.77, y: 0.10, size: 42, label: "Yes", shape: .roundedRect),
                .button([k("Tab")], x: 0.68, y: 0.10, size: 42, label: "Map", shape: .roundedRect),
            ]
            for (i, digit) in (1...7).enumerated() {
                p.controls.append(.button([k("D\(digit)")], x: 0.33 + Double(i) * 0.045, y: 0.92, size: 34, label: "\(digit)",
                                          shape: .roundedRect))
            }
            p.controls[1].style.color = "#FF5A4A"
            p.controls[1].style.opacity = 0.45
            p.touchMouse = .none    // a stray touch would click (Doom fires on the left button)
        case "mouse-only":
            p = InputProfile(id: id, name: "Mouse and keys (desktop)")
            p.controls = [
                .button([.mouse(.right)], x: 0.92, y: 0.88, size: 48, label: "Right", shape: .roundedRect),
            ]
        default:
            return nil
        }
        p.builtin = key
        return p
    }
}

// MARK: JSON

enum ProfileError: Error, Equatable, CustomStringConvertible {
    case notJSON(String)
    case wrongFormat
    case newerVersion(Int)
    case invalid(String)

    var description: String {
        switch self {
        case .notJSON(let why): "The file is not a valid profile (\(why))."
        case .wrongFormat: "The file is not a Diorama input profile."
        case .newerVersion(let v): "The profile was made by a newer Diorama (format version \(v))."
        case .invalid(let why): "The profile is damaged: \(why)."
        }
    }
}

enum ProfileCodec {
    static func encode(_ p: InputProfile) throws -> Data {
        let e = JSONEncoder()
        e.outputFormatting = [.prettyPrinted, .sortedKeys]
        return try e.encode(p)
    }

    /// Decodes and checks a profile. Out-of-range numbers are clamped (listed in `notes`);
    /// what cannot be repaired is an error.
    static func decode(_ data: Data, notes: inout [String]) throws -> InputProfile {
        let json: Any
        do { json = try JSONSerialization.jsonObject(with: data) } catch { throw ProfileError.notJSON("not JSON") }
        guard let object = json as? [String: Any] else { throw ProfileError.wrongFormat }
        guard object["format"] as? String == InputProfile.formatName else { throw ProfileError.wrongFormat }
        if let v = object["version"] as? Int, v > InputProfile.currentVersion { throw ProfileError.newerVersion(v) }
        var p: InputProfile
        do {
            p = try JSONDecoder().decode(InputProfile.self, from: data)
        } catch DecodingError.dataCorrupted(let c) {
            throw ProfileError.invalid(c.debugDescription)
        } catch DecodingError.keyNotFound(let key, let c) {
            throw ProfileError.invalid("\"\(key.stringValue)\" is missing\(path(c.codingPath))")
        } catch DecodingError.typeMismatch(_, let c) {
            throw ProfileError.invalid("wrong type\(path(c.codingPath))")
        } catch DecodingError.valueNotFound(_, let c) {
            throw ProfileError.invalid("missing value\(path(c.codingPath))")
        } catch {
            throw ProfileError.invalid("\(error)")
        }
        try validate(&p, notes: &notes)
        return p
    }

    static func decode(_ data: Data) throws -> InputProfile {
        var notes: [String] = []
        return try decode(data, notes: &notes)
    }

    private static func path(_ keys: [CodingKey]) -> String {
        keys.isEmpty ? "" : " at " + keys.map { $0.intValue.map { "[\($0)]" } ?? $0.stringValue }.joined(separator: ".")
    }

    static func validate(_ p: inout InputProfile, notes: inout [String]) throws {
        p.name = p.name.trimmingCharacters(in: .whitespacesAndNewlines)
        if p.name.isEmpty { p.name = "Imported profile"; notes.append("no name: called \"Imported profile\"") }
        if p.controls.count > 64 { throw ProfileError.invalid("\(p.controls.count) controls (at most 64)") }
        var seen = Set<UUID>()
        func clamp(_ v: inout Double, _ range: ClosedRange<Double>, _ what: String) {
            guard !v.isNaN else { v = range.lowerBound; notes.append("\(what) was not a number"); return }
            if !range.contains(v) { notes.append("\(what) \(v) set to \(min(max(v, range.lowerBound), range.upperBound))") }
            v = min(max(v, range.lowerBound), range.upperBound)
        }
        p.padSlot = min(max(p.padSlot, 0), InputHub.padSlots - 1)
        for i in p.controls.indices {
            var c = p.controls[i]
            if seen.contains(c.id) { c.id = UUID(); notes.append("control \(i + 1) had a duplicate id") }
            seen.insert(c.id)
            clamp(&c.x, 0...1, "control \(i + 1) x")
            clamp(&c.y, 0...1, "control \(i + 1) y")
            clamp(&c.size, 24...400, "control \(i + 1) size")
            if var h = c.height { clamp(&h, 24...600, "control \(i + 1) height"); c.height = h }
            clamp(&c.style.opacity, 0.05...1, "control \(i + 1) opacity")
            if !isColor(c.style.color) { notes.append("control \(i + 1) colour \(c.style.color) replaced"); c.style.color = "#FFFFFF" }
            if c.style.label.count > 24 { c.style.label = String(c.style.label.prefix(24)) }
            switch c.kind {
            case .button:
                guard var b = c.button else { throw ProfileError.invalid("button \(i + 1) has no \"button\" settings") }
                if b.actions.count > 8 { throw ProfileError.invalid("button \(i + 1) has \(b.actions.count) actions (at most 8)") }
                b.actions = b.actions.filter { a in if case .key(let k) = a { return k.isKnown } else { return true } }
                c.button = b
            case .joystick:
                guard var j = c.joystick else { throw ProfileError.invalid("joystick \(i + 1) has no \"joystick\" settings") }
                clamp(&j.deadZone, 0...0.9, "joystick \(i + 1) dead zone")
                clamp(&j.sensitivity, 0.1...5, "joystick \(i + 1) sensitivity")
                clamp(&j.hysteresis, 0...20, "joystick \(i + 1) hysteresis")
                if j.bindings.directions.count != 8 {
                    throw ProfileError.invalid("joystick \(i + 1) has \(j.bindings.directions.count) directions (needs 8)")
                }
                c.joystick = j
            case .trackpad:
                var t = c.trackpad ?? TrackpadConfig()
                clamp(&t.sensitivity, 0.1...10, "mouse area \(i + 1) sensitivity")
                c.trackpad = t
                if c.height == nil { c.height = c.size }
            }
            p.controls[i] = c
        }
    }

    static func isColor(_ s: String) -> Bool {
        s.count == 7 && s.first == "#" && s.dropFirst().allSatisfy(\.isHexDigit)
    }
}

// MARK: storage

/// Profiles on disk (Application Support/Input/Profiles/<id>.json) and which profile each
/// program uses (Application Support/Input/assignments.json: "<bottle id>|<C:\path>" -> id).
final class ProfileStorage {
    let directory: URL
    private var assignmentsURL: URL { directory.deletingLastPathComponent().appendingPathComponent("assignments.json") }

    init(directory: URL) {
        self.directory = directory
        try? FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
    }

    static var standard: ProfileStorage {
        let base = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
        return ProfileStorage(directory: base.appendingPathComponent("Input/Profiles", isDirectory: true))
    }

    /// Saved profiles plus the built-ins that were never saved, built-ins first.
    func loadAll() -> [InputProfile] {
        var saved: [InputProfile] = []
        let files = (try? FileManager.default.contentsOfDirectory(at: directory, includingPropertiesForKeys: nil)) ?? []
        for url in files where url.pathExtension == "json" {
            if let data = try? Data(contentsOf: url), let p = try? ProfileCodec.decode(data) { saved.append(p) }
        }
        var out: [InputProfile] = []
        for b in BuiltinProfiles.all { out.append(saved.first { $0.id == b.id } ?? b) }
        out += saved.filter { p in !BuiltinProfiles.all.contains { $0.id == p.id } }.sorted { $0.name < $1.name }
        return out
    }

    func save(_ p: InputProfile) throws {
        try ProfileCodec.encode(p).write(to: directory.appendingPathComponent("\(p.id.uuidString).json"), options: .atomic)
    }

    func delete(_ id: UUID) {
        try? FileManager.default.removeItem(at: directory.appendingPathComponent("\(id.uuidString).json"))
    }

    func loadAssignments() -> [String: UUID] {
        guard let data = try? Data(contentsOf: assignmentsURL),
              let raw = try? JSONDecoder().decode([String: String].self, from: data) else { return [:] }
        return raw.compactMapValues(UUID.init(uuidString:))
    }

    func saveAssignments(_ a: [String: UUID]) {
        if let data = try? JSONEncoder().encode(a.mapValues(\.uuidString)) { try? data.write(to: assignmentsURL, options: .atomic) }
    }

    static func assignmentKey(bottle: String, program: String) -> String { "\(bottle)|\(program.lowercased())" }
}
