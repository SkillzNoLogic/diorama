import Foundation

// The PC keyboard as Windows sees it: every key with its scan code (set 1, as in WM_KEYDOWN's
// lParam), the 0xE0 prefix ("extended"), its virtual-key code on a US layout and the USB HID
// usage (page 7) a hardware keyboard reports for it. One table for the on-screen PC keyboard,
// the key picker of the Input Builder, the hardware keyboard (GCKeyboard / UIPress) and the
// launch-argument scripts. Nothing here needs UIKit: tests/input runs it on the Mac.

/// One key of a PC keyboard. `id` is the stable name used in profiles (JSON) and scripts.
struct PCKey: Hashable, Codable, Comparable, CustomStringConvertible {
    let id: String

    init(_ id: String) { self.id = id }

    init(from decoder: Decoder) throws { id = try decoder.singleValueContainer().decode(String.self) }
    func encode(to encoder: Encoder) throws {
        var c = encoder.singleValueContainer()
        try c.encode(id)
    }

    var info: PCKeyInfo? { PCKeyTable.byID[id] }
    var isKnown: Bool { info != nil }
    var label: String { info?.label ?? id }
    var description: String { id }
    static func < (a: PCKey, b: PCKey) -> Bool { a.id < b.id }
}

enum PCKeyGroup: String, CaseIterable, Codable {
    case letters, digits, function, modifiers, editing, navigation, symbols, numpad, system

    var title: String {
        switch self {
        case .letters: "Letters"
        case .digits: "Number row"
        case .function: "Function keys"
        case .modifiers: "Modifiers"
        case .editing: "Enter, Esc, Tab, Space"
        case .navigation: "Arrows and navigation"
        case .symbols: "Symbols"
        case .numpad: "Numeric keypad"
        case .system: "System"
        }
    }
}

struct PCKeyInfo: Equatable {
    let id: String
    let label: String
    /// Scan code set 1 without the prefix.
    let scan: UInt8
    /// Sent with the 0xE0 prefix (KEYEVENTF_EXTENDEDKEY).
    let extended: Bool
    /// Windows virtual-key code (US layout; for the modifiers the left / right specific one).
    let vk: UInt8
    /// USB HID usage on the keyboard page (0x07); nil if a keyboard has no such usage.
    let hid: Int?
    let group: PCKeyGroup
    /// false: the driver interface cannot send it (Pause needs the 0xE1 prefix).
    var sendable: Bool = true

    var isModifier: Bool { group == .modifiers && id != "CapsLock" }
    /// The value of WINIOS_KEY_EXTENDED if extended.
    var driverFlags: UInt32 { extended ? 0x0002 : 0 }
}

enum PCKeyTable {
    static let all: [PCKeyInfo] = {
        var t: [PCKeyInfo] = []
        func add(_ id: String, _ label: String, _ scan: UInt8, ext: Bool = false, vk: UInt8, hid: Int?, _ g: PCKeyGroup,
                 sendable: Bool = true) {
            t.append(PCKeyInfo(id: id, label: label, scan: scan, extended: ext, vk: vk, hid: hid, group: g, sendable: sendable))
        }
        // Letters: HID 0x04... in alphabetical order; scan codes by position.
        let letterScans: [UInt8] = [0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26, 0x32,
                                    0x31, 0x18, 0x19, 0x10, 0x13, 0x1F, 0x14, 0x16, 0x2F, 0x11, 0x2D, 0x15, 0x2C]
        for (i, scan) in letterScans.enumerated() {
            let c = String(UnicodeScalar(UInt8(65 + i)))
            add(c, c, scan, vk: UInt8(65 + i), hid: 0x04 + i, .letters)
        }
        // Number row 1..9, 0.
        for i in 0..<10 {
            let digit = (i + 1) % 10
            add("D\(digit)", "\(digit)", UInt8(0x02 + i), vk: UInt8(48 + digit), hid: 0x1E + i, .digits)
        }
        add("Enter", "Enter", 0x1C, vk: 0x0D, hid: 0x28, .editing)
        add("Escape", "Esc", 0x01, vk: 0x1B, hid: 0x29, .editing)
        add("Backspace", "Backspace", 0x0E, vk: 0x08, hid: 0x2A, .editing)
        add("Tab", "Tab", 0x0F, vk: 0x09, hid: 0x2B, .editing)
        add("Space", "Space", 0x39, vk: 0x20, hid: 0x2C, .editing)
        add("Minus", "-", 0x0C, vk: 0xBD, hid: 0x2D, .symbols)
        add("Equals", "=", 0x0D, vk: 0xBB, hid: 0x2E, .symbols)
        add("LeftBracket", "[", 0x1A, vk: 0xDB, hid: 0x2F, .symbols)
        add("RightBracket", "]", 0x1B, vk: 0xDD, hid: 0x30, .symbols)
        add("Backslash", "\\", 0x2B, vk: 0xDC, hid: 0x31, .symbols)
        add("Semicolon", ";", 0x27, vk: 0xBA, hid: 0x33, .symbols)
        add("Quote", "'", 0x28, vk: 0xDE, hid: 0x34, .symbols)
        add("Grave", "`", 0x29, vk: 0xC0, hid: 0x35, .symbols)
        add("Comma", ",", 0x33, vk: 0xBC, hid: 0x36, .symbols)
        add("Period", ".", 0x34, vk: 0xBE, hid: 0x37, .symbols)
        add("Slash", "/", 0x35, vk: 0xBF, hid: 0x38, .symbols)
        add("IntlBackslash", "\\ (ISO)", 0x56, vk: 0xE2, hid: 0x64, .symbols)
        add("CapsLock", "Caps Lock", 0x3A, vk: 0x14, hid: 0x39, .modifiers)
        for i in 0..<10 { add("F\(i + 1)", "F\(i + 1)", UInt8(0x3B + i), vk: UInt8(0x70 + i), hid: 0x3A + i, .function) }
        add("F11", "F11", 0x57, vk: 0x7A, hid: 0x44, .function)
        add("F12", "F12", 0x58, vk: 0x7B, hid: 0x45, .function)
        let f13Scans: [UInt8] = [0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6A, 0x6B, 0x6C, 0x6D, 0x6E, 0x76]
        for (i, scan) in f13Scans.enumerated() { add("F\(13 + i)", "F\(13 + i)", scan, vk: UInt8(0x7C + i), hid: 0x68 + i, .function) }
        add("PrintScreen", "Print Screen", 0x37, ext: true, vk: 0x2C, hid: 0x46, .system)
        add("ScrollLock", "Scroll Lock", 0x46, vk: 0x91, hid: 0x47, .system)
        add("Pause", "Pause", 0x45, vk: 0x13, hid: 0x48, .system, sendable: false)   // E1 1D 45: no way to send
        add("Insert", "Insert", 0x52, ext: true, vk: 0x2D, hid: 0x49, .navigation)
        add("Home", "Home", 0x47, ext: true, vk: 0x24, hid: 0x4A, .navigation)
        add("PageUp", "Page Up", 0x49, ext: true, vk: 0x21, hid: 0x4B, .navigation)
        add("Delete", "Delete", 0x53, ext: true, vk: 0x2E, hid: 0x4C, .navigation)
        add("End", "End", 0x4F, ext: true, vk: 0x23, hid: 0x4D, .navigation)
        add("PageDown", "Page Down", 0x51, ext: true, vk: 0x22, hid: 0x4E, .navigation)
        add("Right", "→", 0x4D, ext: true, vk: 0x27, hid: 0x4F, .navigation)
        add("Left", "←", 0x4B, ext: true, vk: 0x25, hid: 0x50, .navigation)
        add("Down", "↓", 0x50, ext: true, vk: 0x28, hid: 0x51, .navigation)
        add("Up", "↑", 0x48, ext: true, vk: 0x26, hid: 0x52, .navigation)
        add("NumLock", "Num Lock", 0x45, vk: 0x90, hid: 0x53, .numpad)
        add("NumpadDivide", "Num /", 0x35, ext: true, vk: 0x6F, hid: 0x54, .numpad)
        add("NumpadMultiply", "Num *", 0x37, vk: 0x6A, hid: 0x55, .numpad)
        add("NumpadSubtract", "Num -", 0x4A, vk: 0x6D, hid: 0x56, .numpad)
        add("NumpadAdd", "Num +", 0x4E, vk: 0x6B, hid: 0x57, .numpad)
        add("NumpadEnter", "Num Enter", 0x1C, ext: true, vk: 0x0D, hid: 0x58, .numpad)
        let padScans: [UInt8] = [0x4F, 0x50, 0x51, 0x4B, 0x4C, 0x4D, 0x47, 0x48, 0x49]
        for (i, scan) in padScans.enumerated() { add("Numpad\(i + 1)", "Num \(i + 1)", scan, vk: UInt8(0x61 + i), hid: 0x59 + i, .numpad) }
        add("Numpad0", "Num 0", 0x52, vk: 0x60, hid: 0x62, .numpad)
        add("NumpadDecimal", "Num .", 0x53, vk: 0x6E, hid: 0x63, .numpad)
        add("Menu", "Menu", 0x5D, ext: true, vk: 0x5D, hid: 0x65, .system)
        add("LeftCtrl", "Ctrl", 0x1D, vk: 0xA2, hid: 0xE0, .modifiers)
        add("LeftShift", "Shift", 0x2A, vk: 0xA0, hid: 0xE1, .modifiers)
        add("LeftAlt", "Alt", 0x38, vk: 0xA4, hid: 0xE2, .modifiers)
        add("LeftWin", "Win", 0x5B, ext: true, vk: 0x5B, hid: 0xE3, .modifiers)
        add("RightCtrl", "Right Ctrl", 0x1D, ext: true, vk: 0xA3, hid: 0xE4, .modifiers)
        add("RightShift", "Right Shift", 0x36, vk: 0xA1, hid: 0xE5, .modifiers)
        add("RightAlt", "Right Alt", 0x38, ext: true, vk: 0xA5, hid: 0xE6, .modifiers)
        add("RightWin", "Right Win", 0x5C, ext: true, vk: 0x5C, hid: 0xE7, .modifiers)
        // Japanese / Brazilian keys (ABNT / JIS keyboards)
        add("IntlRo", "Ro", 0x73, vk: 0xC1, hid: 0x87, .symbols)
        add("KanaMode", "Kana", 0x70, vk: 0x15, hid: 0x88, .system)
        add("IntlYen", "¥", 0x7D, vk: 0xDC, hid: 0x89, .symbols)
        add("Convert", "Henkan", 0x79, vk: 0x1C, hid: 0x8A, .system)
        add("NonConvert", "Muhenkan", 0x7B, vk: 0x1D, hid: 0x8B, .system)
        return t
    }()

    static let byID: [String: PCKeyInfo] = Dictionary(uniqueKeysWithValues: all.map { ($0.id, $0) })
    private static let byLowerID: [String: PCKeyInfo] = Dictionary(uniqueKeysWithValues: all.map { ($0.id.lowercased(), $0) })

    /// HID usage -> key. Besides each key's own usage: the non-US # key (0x32) is the key at the
    /// position of the US backslash and has its scan code, as on Windows.
    static let byHID: [Int: PCKeyInfo] = {
        var t: [Int: PCKeyInfo] = [:]
        for k in all { if let h = k.hid { t[h] = k } }
        t[0x32] = byID["Backslash"]
        return t
    }()

    static let hidAliases: [Int: String] = [0x32: "Backslash"]

    static func key(hidUsage: Int) -> PCKey? { byHID[hidUsage].map { PCKey($0.id) } }

    /// A name from a script or a profile: the id in any case, or a common alias.
    static func key(named raw: String) -> PCKey? {
        let n = raw.lowercased()
        if let k = byLowerID[n] { return PCKey(k.id) }
        let aliases: [String: String] = [
            "esc": "Escape", "return": "Enter", "bksp": "Backspace", "bs": "Backspace", "del": "Delete", "ins": "Insert",
            "pgup": "PageUp", "pgdn": "PageDown", "ctrl": "LeftCtrl", "control": "LeftCtrl", "shift": "LeftShift",
            "alt": "LeftAlt", "win": "LeftWin", "lctrl": "LeftCtrl", "rctrl": "RightCtrl", "lshift": "LeftShift",
            "rshift": "RightShift", "lalt": "LeftAlt", "ralt": "RightAlt", "lwin": "LeftWin", "rwin": "RightWin",
            "altgr": "RightAlt", "spacebar": "Space", "-": "Minus", "=": "Equals", "[": "LeftBracket", "]": "RightBracket",
            "\\": "Backslash", ";": "Semicolon", "'": "Quote", "`": "Grave", ",": "Comma", ".": "Period", "/": "Slash",
            " ": "Space", "prtsc": "PrintScreen", "apps": "Menu",
        ]
        if let id = aliases[n] { return PCKey(id) }
        if n.count == 1, let c = n.first, c.isNumber { return PCKey("D\(c)") }
        return nil
    }

    private static let byScan: [Int: PCKeyInfo] = {
        var t: [Int: PCKeyInfo] = [:]
        for k in all where k.sendable { t[scanKey(k)] = k }
        return t
    }()

    /// The key with that scan code (what the M3 keyboard paths send).
    static func key(scan: UInt32, extended: Bool) -> PCKey? {
        byScan[Int(scan & 0xff) | (extended ? 0x100 : 0)].map { PCKey($0.id) }
    }

    /// The scan code with the extended flag in bit 8 (0x1xx), unique per key except Pause.
    static func scanKey(_ k: PCKeyInfo) -> Int { Int(k.scan) | (k.extended ? 0x100 : 0) }
}
