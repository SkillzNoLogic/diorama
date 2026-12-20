import Foundation

// What the on-screen keyboard of the Windows desktop sends (Views/DesktopKeyboard.swift is
// the UIKit side). Nothing here needs UIKit: tests/app-flow runs it on the Mac.
//
// Plain typing goes out as text (UTF-16 code units, the focus window gets WM_CHAR). A key of
// the accessory bar, or a character typed while Ctrl / Alt / Shift is armed there, goes out
// as real key presses (PC scan codes, US layout), so Ctrl+S, Alt+F or Shift+Tab work.

/// One event for the Wine driver's key entry (wi_display_key).
struct KeyStroke: Equatable {
    var code: UInt32
    var flags: UInt32

    // The values of WINIOS_KEY_UP / _EXTENDED / _UNICODE in Runtime/winios_display.h.
    static let up: UInt32 = 0x0001
    static let extended: UInt32 = 0x0002
    static let unicode: UInt32 = 0x0004

    var isUp: Bool { flags & Self.up != 0 }
    var isUnicode: Bool { flags & Self.unicode != 0 }
}

/// The latching modifiers of the accessory bar.
enum KeyModifier: String, CaseIterable {
    case ctrl, alt, shift          // in the order they are pressed (released in reverse)

    var scanCode: UInt32 {
        switch self {
        case .ctrl: 0x1D
        case .alt: 0x38
        case .shift: 0x2A
        }
    }

    var label: String {
        switch self {
        case .ctrl: "Ctrl"
        case .alt: "Alt"
        case .shift: "Shift"
        }
    }

    /// Names accepted by -wine-chord.
    init?(name: String) {
        switch name.lowercased() {
        case "ctrl", "control", "ctl": self = .ctrl
        case "alt": self = .alt
        case "shift": self = .shift
        default: return nil
        }
    }
}

/// Keys a Windows program needs and the iOS keyboard doesn't have.
enum SpecialKey: String, CaseIterable {
    case esc, tab, enter, backspace, space
    case left, down, up, right
    case home, end, pageUp, pageDown, insert, delete
    case f1, f2, f3, f4, f5, f6, f7, f8, f9, f10, f11, f12

    /// PC scan code (set 1) and whether it carries the 0xE0 prefix.
    var scan: (code: UInt32, extended: Bool) {
        switch self {
        case .esc: (0x01, false)
        case .tab: (0x0F, false)
        case .enter: (0x1C, false)
        case .backspace: (0x0E, false)
        case .space: (0x39, false)
        case .left: (0x4B, true)
        case .down: (0x50, true)
        case .up: (0x48, true)
        case .right: (0x4D, true)
        case .home: (0x47, true)
        case .end: (0x4F, true)
        case .pageUp: (0x49, true)
        case .pageDown: (0x51, true)
        case .insert: (0x52, true)
        case .delete: (0x53, true)
        case .f1: (0x3B, false)
        case .f2: (0x3C, false)
        case .f3: (0x3D, false)
        case .f4: (0x3E, false)
        case .f5: (0x3F, false)
        case .f6: (0x40, false)
        case .f7: (0x41, false)
        case .f8: (0x42, false)
        case .f9: (0x43, false)
        case .f10: (0x44, false)
        case .f11: (0x57, false)
        case .f12: (0x58, false)
        }
    }

    var label: String {
        switch self {
        case .esc: "Esc"
        case .tab: "Tab"
        case .enter: "Enter"
        case .backspace: "Bksp"
        case .space: "Space"
        case .left: "←"
        case .down: "↓"
        case .up: "↑"
        case .right: "→"
        case .home: "Home"
        case .end: "End"
        case .pageUp: "PgUp"
        case .pageDown: "PgDn"
        case .insert: "Ins"
        case .delete: "Del"
        default: rawValue.uppercased()      // F1 ... F12
        }
    }

    /// Names accepted by -wine-chord (besides the raw values, lowercased).
    init?(name: String) {
        let n = name.lowercased()
        switch n {
        case "escape": self = .esc
        case "return": self = .enter
        case "bs", "bksp": self = .backspace
        case "pgup", "pageup": self = .pageUp
        case "pgdn", "pagedown", "pgdown": self = .pageDown
        case "ins": self = .insert
        case "del": self = .delete
        default:
            guard let key = SpecialKey.allCases.first(where: { $0.rawValue.lowercased() == n }) else { return nil }
            self = key
        }
    }

    /// The keys of the accessory bar, left to right (the modifiers come after Tab).
    static let barKeys: [SpecialKey] = [.left, .down, .up, .right, .home, .end, .pageUp, .pageDown, .delete, .insert,
                                        .f1, .f2, .f3, .f4, .f5, .f6, .f7, .f8, .f9, .f10, .f11, .f12]
}

/// Character -> key of a US keyboard.
enum USKeyboard {
    private static let rows: [(plain: String, shifted: String, first: UInt32)] = [
        ("1234567890-=", "!@#$%^&*()_+", 0x02),
        ("qwertyuiop[]", "QWERTYUIOP{}", 0x10),
        ("asdfghjkl;'", "ASDFGHJKL:\"", 0x1E),
        ("`", "~", 0x29),
        ("\\", "|", 0x2B),
        ("zxcvbnm,./", "ZXCVBNM<>?", 0x2C),
        (" ", " ", 0x39),
    ]

    private static let table: [Character: (scan: UInt32, shift: Bool)] = {
        var t: [Character: (scan: UInt32, shift: Bool)] = [:]
        for row in rows {
            for (i, c) in row.shifted.enumerated() { t[c] = (row.first + UInt32(i), true) }
            for (i, c) in row.plain.enumerated() { t[c] = (row.first + UInt32(i), false) }   // " " stays unshifted
        }
        return t
    }()

    /// The key that types `c`, and whether Shift has to be held. nil: not on a US keyboard.
    static func key(for c: Character) -> (scan: UInt32, shift: Bool)? { table[c] }
}

/// The accessory bar's Ctrl / Alt / Shift: a tap arms a modifier for the next key, a second
/// tap disarms it, and the next key uses up everything that is armed.
struct ModifierLatch: Equatable {
    private(set) var armed: Set<KeyModifier> = []

    var isEmpty: Bool { armed.isEmpty }
    func isArmed(_ m: KeyModifier) -> Bool { armed.contains(m) }

    /// Returns whether the modifier is armed now.
    @discardableResult mutating func toggle(_ m: KeyModifier) -> Bool {
        if armed.remove(m) != nil { return false }
        armed.insert(m)
        return true
    }

    /// The armed modifiers in press order; nothing is armed afterwards.
    mutating func take() -> [KeyModifier] {
        defer { armed = [] }
        return KeyModifier.allCases.filter { armed.contains($0) }
    }
}

/// Turns what the keyboard and the accessory bar produce into key events.
struct KeyboardTranslator {
    var latch = ModifierLatch()

    /// A scan-code key press with modifiers held around it.
    static func press(scan: UInt32, extended: Bool = false, modifiers: [KeyModifier] = []) -> [KeyStroke] {
        let flags = extended ? KeyStroke.extended : 0
        var out = modifiers.map { KeyStroke(code: $0.scanCode, flags: 0) }
        out.append(KeyStroke(code: scan, flags: flags))
        out.append(KeyStroke(code: scan, flags: flags | KeyStroke.up))
        out += modifiers.reversed().map { KeyStroke(code: $0.scanCode, flags: KeyStroke.up) }
        return out
    }

    /// Text as WM_CHAR: a down and an up event per UTF-16 code unit, in order.
    static func unicode(_ text: String) -> [KeyStroke] {
        text.utf16.flatMap { unit in
            [KeyStroke(code: UInt32(unit), flags: KeyStroke.unicode),
             KeyStroke(code: UInt32(unit), flags: KeyStroke.unicode | KeyStroke.up)]
        }
    }

    /// UIKeyInput.insertText: what the software keyboard typed (also a paste or a dictation).
    /// Return, Tab and every character a US keyboard has are key presses; other characters
    /// arrive as WM_CHAR. Armed modifiers apply to the first character only.
    mutating func insert(_ text: String) -> [KeyStroke] {
        var out: [KeyStroke] = []
        for c in text {
            if c == "\n" || c == "\r" || c == "\r\n" {
                out += special(.enter)
            } else if c == "\t" {
                out += special(.tab)
            } else if latch.isEmpty {
                // A key of the US keyboard is pressed as that key, so programs that translate
                // key presses themselves get it too (PuTTY's terminal ignored text sent only as
                // WM_CHAR; seen on the device 2026-12-21). Anything else goes as text.
                if let key = USKeyboard.key(for: c) {
                    out += Self.press(scan: key.scan, modifiers: key.shift ? [.shift] : [])
                } else {
                    out += Self.unicode(String(c))
                }
            } else {
                var modifiers = latch.take()
                if let key = USKeyboard.key(for: c) {
                    // A real key press. "S" or "?" needs Shift held as on a keyboard.
                    if key.shift, !modifiers.contains(.shift) { modifiers.append(.shift) }
                    out += Self.press(scan: key.scan, modifiers: modifiers)
                } else {
                    // Not a key of a US keyboard: there is nothing to press. Shift still
                    // gives the capital; Ctrl and Alt are dropped.
                    out += Self.unicode(modifiers.contains(.shift) ? String(c).uppercased() : String(c))
                }
            }
        }
        return out
    }

    /// UIKeyInput.deleteBackward.
    mutating func deleteBackward() -> [KeyStroke] { special(.backspace) }

    /// A key of the accessory bar (and Return / Tab / Backspace of the keyboard).
    mutating func special(_ key: SpecialKey) -> [KeyStroke] {
        let scan = key.scan
        return Self.press(scan: scan.code, extended: scan.extended, modifiers: latch.take())
    }

    /// A tap on Ctrl / Alt / Shift in the accessory bar. Sends nothing by itself.
    mutating func toggle(_ m: KeyModifier) { latch.toggle(m) }
}

/// While the keyboard is up the desktop keeps its size and is slid up instead, by just
/// enough to keep the point the user last touched above the keyboard (people tap a text
/// field and then open the keyboard).
enum KeyboardSlide {
    /// Free space kept between the point of interest and the top of the keyboard's bar.
    static let margin = 40.0

    /// How far up to move the desktop view, in points.
    /// - viewHeight: height of the desktop view (keyboard down).
    /// - overlap: how much of the view's bottom the keyboard and its bar cover.
    /// - interestY: the point of interest, from the view's top, where it is with the
    ///   keyboard down. nil: nothing was touched yet, the top stays in view.
    /// Never negative, never more than the overlap (no gap above the keyboard), whole points.
    static func amount(viewHeight: Double, overlap: Double, interestY: Double?, margin: Double = margin) -> Double {
        let overlap = min(max(overlap, 0), max(viewHeight, 0))
        guard overlap > 0, let interestY else { return 0 }
        let keyboardTop = viewHeight - overlap
        let needed = min(max(interestY, 0), viewHeight) + margin - keyboardTop
        return min(max(needed, 0), overlap).rounded()
    }
}

// MARK: debug arguments (DesktopDiagnostics in Views/DesktopView.swift)

/// -wine-type=<text>@<s>[;<text>@<s>…]: type text through the software keyboard's path, s
/// seconds after the Windows desktop started. Escapes in the text: \n Return, \b Backspace,
/// \t Tab, \\ backslash, \xHH any other character by its hex code (\x3b for a semicolon,
/// which otherwise separates entries; \x40 for an @ in front of a number at the end).
struct TypeCommand: Equatable {
    enum Item: Equatable {
        case text(String)      // goes to insertText, character by character
        case backspace         // goes to deleteBackward
    }
    var time: Double
    var items: [Item]

    static func parse(_ argument: String) -> [TypeCommand] {
        argument.split(separator: ";").compactMap { spec in
            guard let at = spec.lastIndex(of: "@"), let time = Double(spec[spec.index(after: at)...]) else { return nil }
            let items = unescape(String(spec[..<at]))
            return items.isEmpty ? nil : TypeCommand(time: time, items: items)
        }
    }

    static func unescape(_ raw: String) -> [Item] {
        var items: [Item] = []
        var text = ""
        func flush() { if !text.isEmpty { items.append(.text(text)); text = "" } }
        var i = raw.startIndex
        while i < raw.endIndex {
            let c = raw[i]
            i = raw.index(after: i)
            guard c == "\\", i < raw.endIndex else { text.append(c); continue }
            let e = raw[i]
            i = raw.index(after: i)
            switch e {
            case "n": text.append("\n")
            case "t": text.append("\t")
            case "\\": text.append("\\")
            case "b": flush(); items.append(.backspace)
            case "x":
                let hex = raw[i...].prefix(2)
                if hex.count == 2, let v = UInt32(hex, radix: 16), let scalar = Unicode.Scalar(v) {
                    text.unicodeScalars.append(scalar)
                    i = raw.index(i, offsetBy: 2)
                } else {
                    text.append("\\x")
                }
            default: text.append("\\"); text.append(e)       // not an escape: as typed
            }
        }
        flush()
        return items
    }
}

/// -wine-chord=<mods>+<key>@<s>[;…]: arm the accessory bar's modifiers, then press the key.
/// mods: ctrl, alt, shift (any number, also none). key: one character (a key of the US
/// keyboard) or esc tab enter backspace space left right up down home end pgup pgdn ins del
/// f1…f12. Examples: ctrl+s@9  alt+f@9  ctrl+shift+s@12  alt+f4@20  ctrl+home@5  f5@6
struct ChordCommand: Equatable {
    enum Key: Equatable {
        case character(Character)
        case special(SpecialKey)
    }
    var time: Double
    var modifiers: [KeyModifier]
    var key: Key

    static func parse(_ argument: String) -> [ChordCommand] {
        argument.split(separator: ";").compactMap { spec in
            guard let at = spec.lastIndex(of: "@"), let time = Double(spec[spec.index(after: at)...]) else { return nil }
            return parse(chord: String(spec[..<at])).map { ChordCommand(time: time, modifiers: $0.modifiers, key: $0.key) }
        }
    }

    static func parse(chord: String) -> (modifiers: [KeyModifier], key: Key)? {
        // "ctrl++": the key is the plus sign.
        var parts = chord.split(separator: "+", omittingEmptySubsequences: false).map(String.init)
        if chord == "+" || chord.hasSuffix("++") {
            parts.removeLast(2)
            parts.append("+")
        }
        guard let name = parts.last, !name.isEmpty else { return nil }
        var modifiers: [KeyModifier] = []
        for part in parts.dropLast() {
            guard let m = KeyModifier(name: part) else { return nil }
            if !modifiers.contains(m) { modifiers.append(m) }
        }
        if name.count == 1 { return (modifiers, .character(Character(name))) }
        guard let key = SpecialKey(name: name) else { return nil }
        return (modifiers, .special(key))
    }
}
