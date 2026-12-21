import Foundation

// -input-script=<action>@<seconds>[;<action>@<seconds>...]: timed input, seconds after the
// Windows desktop started, for runs driven from the Mac with nobody at the phone. Every action
// enters the hub at the level of the real source (the touch control, the GCKeyboard / GCMouse /
// GCController callback), so the same code runs as with fingers and devices.
//
//   stick:<n>:<degrees>[:<0..1>]   joystick n (1 = first joystick of the profile) to that angle,
//                                  0 = up, clockwise, at that deflection (default 1)
//   stick:<n>:release              thumb lifted
//   btn:<n or label>:down|up|tap   touch button n (1 = first button) or the one with that label
//   osk:show | osk:hide            the on-screen PC keyboard
//   osk:<key>:down|up|tap          a key of the on-screen PC keyboard (PCKey id: W, LeftShift, F5...)
//   key:<key>:down|up|tap          hardware keyboard (as GCKeyboard reports it)
//   mouse:move:<dx>,<dy>           hardware mouse motion (as GCMouse reports it, points)
//   mouse:btn:<left|right|middle|x1|x2>:down|up|tap
//   mouse:wheel:<dy>[,<dx>]        notches (> 0 away from the user / right)
//   pad:<n>:connect|disconnect     a virtual physical controller n (0...3)
//   pad:<n>:btn:<a|b|x|y|lb|rb|lt|rt|l3|r3|menu|options|home|up|down|left|right>:down|up|tap
//   pad:<n>:axis:<lx|ly|rx|ry|lt|rt>:<value>
//   profile:<name>                 switch the touch-control profile
//   focus:lost | focus:back        as when the app resigns / regains active
//   capture:on|off|auto            mouse capture
//   log:<text>                     a marker line in the log
struct InputScriptStep: Equatable {
    var time: Double
    var action: InputScriptAction
}

enum Press: String, Equatable { case down, up, tap }

enum InputScriptAction: Equatable {
    case stick(Int, degrees: Double, amount: Double)
    case stickRelease(Int)
    case button(String, Press)
    case oskVisible(Bool)
    case osk(PCKey, Press)
    case key(PCKey, Press)
    case mouseMove(Double, Double)
    case mouseButton(MouseButton, Press)
    case wheel(Double, Double)
    case padConnect(Int, Bool)
    case padButton(Int, ControllerElement, Press)
    case padAxis(Int, String, Double)
    case profile(String)
    case focus(Bool)
    case capture(String)
    case log(String)
}

enum InputScript {
    /// Parses the argument; entries that are not understood are returned in `errors`.
    static func parse(_ argument: String, errors: inout [String]) -> [InputScriptStep] {
        var steps: [InputScriptStep] = []
        for raw in argument.split(separator: ";") {
            let spec = String(raw).trimmingCharacters(in: .whitespaces)
            guard let at = spec.lastIndex(of: "@"), let t = Double(spec[spec.index(after: at)...]),
                  let action = parseAction(String(spec[..<at])) else {
                errors.append(spec)
                continue
            }
            steps.append(InputScriptStep(time: t, action: action))
        }
        return steps.sorted { $0.time < $1.time }
    }

    static func parseAction(_ s: String) -> InputScriptAction? {
        let p = s.split(separator: ":", omittingEmptySubsequences: false).map(String.init)
        guard let head = p.first?.lowercased() else { return nil }
        func press(_ i: Int) -> Press? { p.count > i ? Press(rawValue: p[i].lowercased()) : nil }
        switch head {
        case "stick":
            guard p.count >= 3, let n = Int(p[1]) else { return nil }
            if p[2].lowercased() == "release" { return .stickRelease(n) }
            guard let deg = Double(p[2]) else { return nil }
            let amount = p.count > 3 ? Double(p[3]) ?? -1 : 1
            guard (0...1).contains(amount) else { return nil }
            return .stick(n, degrees: deg, amount: amount)
        case "btn":
            guard p.count == 3, let pr = press(2) else { return nil }
            return .button(p[1], pr)
        case "osk":
            if p.count == 2 {
                switch p[1].lowercased() {
                case "show": return .oskVisible(true)
                case "hide": return .oskVisible(false)
                default: return nil
                }
            }
            guard p.count == 3, let k = PCKeyTable.key(named: p[1]), let pr = press(2) else { return nil }
            return .osk(k, pr)
        case "key":
            guard p.count == 3, let k = PCKeyTable.key(named: p[1]), let pr = press(2) else { return nil }
            return .key(k, pr)
        case "mouse":
            guard p.count >= 3 else { return nil }
            switch p[1].lowercased() {
            case "move":
                let xy = p[2].split(separator: ",").compactMap { Double($0) }
                guard xy.count == 2 else { return nil }
                return .mouseMove(xy[0], xy[1])
            case "btn":
                guard p.count == 4, let b = MouseButton(rawValue: p[2].lowercased()), let pr = press(3) else { return nil }
                return .mouseButton(b, pr)
            case "wheel":
                let v = p[2].split(separator: ",").compactMap { Double($0) }
                guard v.count == 1 || v.count == 2 else { return nil }
                return .wheel(v[0], v.count == 2 ? v[1] : 0)
            default: return nil
            }
        case "pad":
            guard p.count >= 3, let n = Int(p[1]), (0..<InputHub.padSlots).contains(n) else { return nil }
            switch p[2].lowercased() {
            case "connect": return .padConnect(n, true)
            case "disconnect": return .padConnect(n, false)
            case "btn":
                guard p.count == 5, let e = ControllerElement(rawValue: p[3].lowercased()), let pr = press(4) else { return nil }
                return .padButton(n, e, pr)
            case "axis":
                let axes = ["lx", "ly", "rx", "ry", "lt", "rt"]
                guard p.count == 5, axes.contains(p[3].lowercased()), let v = Double(p[4]), (-1...1).contains(v) else { return nil }
                return .padAxis(n, p[3].lowercased(), v)
            default: return nil
            }
        case "profile":
            guard p.count >= 2 else { return nil }
            return .profile(p.dropFirst().joined(separator: ":"))
        case "focus":
            guard p.count == 2 else { return nil }
            switch p[1].lowercased() {
            case "lost": return .focus(false)
            case "back": return .focus(true)
            default: return nil
            }
        case "capture":
            guard p.count == 2, ["on", "off", "auto"].contains(p[1].lowercased()) else { return nil }
            return .capture(p[1].lowercased())
        case "log":
            return .log(p.dropFirst().joined(separator: ":"))
        default:
            return nil
        }
    }

    /// The thumb offset for an angle (0 = up, clockwise) and a deflection: x right, y up.
    static func offset(degrees: Double, amount: Double) -> (x: Double, y: Double) {
        let r = degrees * .pi / 180
        return (sin(r) * amount, cos(r) * amount)
    }
}

/// When a hardware mouse moves the Windows cursor by relative motion (captured: games that
/// hide or confine the cursor) and when by an absolute pointer (desktop programs).
enum CaptureMode: String, Codable, CaseIterable {
    case auto, on, off
    var label: String {
        switch self {
        case .auto: "Automatic (follow the program)"
        case .on: "Always captured"
        case .off: "Never captured"
        }
    }
}

enum CapturePolicy {
    /// visible / clipped / clip rect: what the Windows program did (winios_cursor_state).
    static func captured(mode: CaptureMode, cursorVisible: Bool, clipped: Bool, clip: (l: Int, t: Int, r: Int, b: Int),
                         desktop: (w: Int, h: Int)) -> Bool {
        switch mode {
        case .on: return true
        case .off: return false
        case .auto:
            if !cursorVisible { return true }
            guard clipped else { return false }
            // confined to less than the whole desktop (a full-screen window's clip is the desktop)
            return clip.l > 0 || clip.t > 0 || clip.r < desktop.w || clip.b < desktop.h
        }
    }
}
