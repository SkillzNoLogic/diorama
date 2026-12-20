import Foundation

/// A Windows program installed into a bottle.
struct WinProgram: Codable, Identifiable, Hashable {
    var id = UUID()
    var name: String
    /// Path relative to the bottle's drive_c, Windows-style folders kept as-is.
    var relativePath: String
    var pe: PEInfo?
    /// Extra command-line arguments, as typed (split with `ArgumentSplitter.split`).
    var arguments: String?

    init(name: String, relativePath: String, pe: PEInfo? = nil, arguments: String? = nil) {
        self.name = name
        self.relativePath = relativePath
        self.pe = pe
        self.arguments = arguments
    }

    var windowsPath: String { WindowsPath.windows(fromRelative: relativePath) }
}

enum WindowsVersion: String, Codable, CaseIterable, Identifiable {
    case win11, win10, win7, winxp
    var id: String { rawValue }
    var label: String {
        switch self {
        case .win11: "Windows 11"
        case .win10: "Windows 10"
        case .win7: "Windows 7"
        case .winxp: "Windows XP"
        }
    }
}

/// Size of the Windows desktop a bottle's programs get. The size is fixed when Wine starts.
/// Stored as text: "fit", "fit-landscape" or "<width>x<height>".
enum ScreenMode: Hashable, Codable {
    /// The desktop view's size in points (times the launch scale): what the device shows 1:1.
    case fit
    /// The same, after turning the screen to landscape.
    case fitLandscape
    /// A fixed desktop, scaled to fit the view. Wider than tall turns the screen to landscape.
    case fixed(width: Int, height: Int)

    static let presets: [ScreenMode] = [.fit, .fitLandscape, .fixed(width: 800, height: 600),
                                        .fixed(width: 1024, height: 768), .fixed(width: 1280, height: 720)]
    static let sizeLimits = 320...4096

    init?(text: String) {
        switch text.lowercased() {
        case "fit", "device": self = .fit
        case "fit-landscape", "landscape": self = .fitLandscape
        default:
            let parts = text.lowercased().split(separator: "x")
            guard parts.count == 2, let w = Int(parts[0]), let h = Int(parts[1]),
                  Self.sizeLimits.contains(w), Self.sizeLimits.contains(h) else { return nil }
            self = .fixed(width: w, height: h)
        }
    }

    var text: String {
        switch self {
        case .fit: "fit"
        case .fitLandscape: "fit-landscape"
        case .fixed(let w, let h): "\(w)x\(h)"
        }
    }

    var label: String {
        switch self {
        case .fit: "Fit to device"
        case .fitLandscape: "Fit to device (landscape)"
        case .fixed(let w, let h): "\(w) × \(h)"
        }
    }

    enum Orientation { case portrait, landscape }

    /// The interface orientation this mode asks for, nil = leave the device as it is.
    var orientation: Orientation? {
        switch self {
        case .fit: nil
        case .fitLandscape: .landscape
        case .fixed(let w, let h): w > h ? .landscape : .portrait
        }
    }

    /// Whether the desktop size depends on the view (so the view has to be in its final
    /// orientation before Wine starts).
    var dependsOnView: Bool {
        if case .fixed = self { return false }
        return true
    }

    /// Desktop size in Windows pixels for a view of `viewSize` points.
    func desktopSize(viewWidth: Double, viewHeight: Double, scale: Double) -> (width: Int, height: Int) {
        switch self {
        case .fit, .fitLandscape:
            (max(Int((viewWidth * scale).rounded()), 320), max(Int((viewHeight * scale).rounded()), 200))
        case .fixed(let w, let h):
            (w, h)
        }
    }

    init(from decoder: Decoder) throws {
        let text = try decoder.singleValueContainer().decode(String.self)
        self = ScreenMode(text: text) ?? .fit
    }

    func encode(to encoder: Encoder) throws {
        var c = encoder.singleValueContainer()
        try c.encode(text)
    }
}

/// A bottle is an isolated Wine prefix (its own C: drive and registry),
/// the same idea as a CrossOver bottle.
struct Bottle: Codable, Identifiable, Hashable {
    var id = UUID()
    var name: String
    var windowsVersion: WindowsVersion = .win10
    var createdAt = Date()
    var programs: [WinProgram] = []
    var screen: ScreenMode = .fit

    init(name: String, windowsVersion: WindowsVersion = .win10) {
        self.name = name
        self.windowsVersion = windowsVersion
    }

    // Written out so bottle.json files from older builds (no `screen`) still load.
    enum CodingKeys: String, CodingKey { case id, name, windowsVersion, createdAt, programs, screen }

    init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        id = try c.decode(UUID.self, forKey: .id)
        name = try c.decode(String.self, forKey: .name)
        windowsVersion = (try? c.decode(WindowsVersion.self, forKey: .windowsVersion)) ?? .win10
        createdAt = (try? c.decode(Date.self, forKey: .createdAt)) ?? Date()
        programs = (try? c.decode([WinProgram].self, forKey: .programs)) ?? []
        screen = (try? c.decode(ScreenMode.self, forKey: .screen)) ?? .fit
    }
}

/// Where a bottle keeps things, relative to its folder
/// (Application Support/Bottles/<uuid>/).
struct BottleLayout {
    let folder: URL

    var manifest: URL { folder.appendingPathComponent("bottle.json") }
    /// The Wine prefix: registry files, dosdevices, drive_c.
    var prefix: URL { folder.appendingPathComponent("prefix", isDirectory: true) }
    var driveC: URL { prefix.appendingPathComponent("drive_c", isDirectory: true) }
    /// Imported programs: C:\Programs\<name>\.
    var programs: URL { driveC.appendingPathComponent(WindowsPath.programsFolder, isDirectory: true) }
    /// Imports are built here and moved into place when complete.
    var importStaging: URL { folder.appendingPathComponent("import-staging", isDirectory: true) }
    var logs: URL { folder.appendingPathComponent("logs", isDirectory: true) }
    var lastRun: URL { folder.appendingPathComponent("last-run.json") }
    var lastRunEvents: URL { folder.appendingPathComponent("last-run.events") }

    /// A prefix that Wine can start from has a registry; the template brings it.
    var prefixIsReady: Bool {
        FileManager.default.fileExists(atPath: prefix.appendingPathComponent("system.reg").path)
    }

    func unixPath(forRelative relative: String) -> URL {
        relative.split(separator: "/").reduce(driveC) { $0.appendingPathComponent(String($1)) }
    }
}

/// Paths on a bottle's C: drive. "Relative" paths are relative to drive_c with forward
/// slashes (`Programs/npp/notepad++.exe`), as stored in bottle.json.
enum WindowsPath {
    static let programsFolder = "Programs"

    static func windows(fromRelative relative: String) -> String {
        "C:\\" + relative.split(separator: "/").joined(separator: "\\")
    }

    /// Accepts `C:\dir\app.exe`, `c:/dir/app.exe`, `\dir\app.exe`, `dir\app.exe` or
    /// `dir/app.exe`. Returns the path relative to drive_c, or nil for another drive, an
    /// empty path, or one that climbs out with `..`.
    static func relative(from spec: String) -> String? {
        var s = spec.trimmingCharacters(in: .whitespaces).replacingOccurrences(of: "\\", with: "/")
        if s.count >= 2, s[s.index(after: s.startIndex)] == ":" {
            guard s.first == "c" || s.first == "C" else { return nil }
            s.removeFirst(2)
        }
        var parts: [Substring] = []
        for part in s.split(separator: "/") {
            if part == "." { continue }
            if part == ".." { return nil }
            parts.append(part)
        }
        return parts.isEmpty ? nil : parts.joined(separator: "/")
    }

    /// The folder part of a relative path ("" for a file directly on C:).
    static func folder(ofRelative relative: String) -> String {
        relative.split(separator: "/").dropLast().joined(separator: "/")
    }

    private static let reserved: Set<String> = {
        var s: Set<String> = ["CON", "PRN", "AUX", "NUL"]
        for i in 1...9 { s.insert("COM\(i)"); s.insert("LPT\(i)") }
        return s
    }()

    /// Makes one path component valid for Windows: no `<>:"/\|?*` or control characters,
    /// no trailing dot or space, not a device name. Never returns an empty string.
    static func sanitize(component: String, fallback: String = "Program") -> String {
        var out = ""
        for u in component.unicodeScalars {
            if u.value < 32 || u.value == 127 || "<>:\"/\\|?*".unicodeScalars.contains(u) { out.append("_") }
            else { out.unicodeScalars.append(u) }
        }
        while let last = out.last, last == "." || last == " " { out.removeLast() }
        out = out.trimmingCharacters(in: .whitespaces)
        if out.count > 80 { out = String(out.prefix(80)).trimmingCharacters(in: .whitespaces) }
        if out.isEmpty || out == "." || out == ".." { return fallback }
        let stem = out.split(separator: ".", omittingEmptySubsequences: false).first.map(String.init) ?? out
        if reserved.contains(stem.uppercased()) { out = "_" + out }
        return out
    }
}

enum ArgumentSplitter {
    /// Splits an argument string the way a shell-less user expects: blanks separate
    /// arguments, double quotes keep blanks, `\"` is a literal quote inside quotes.
    static func split(_ text: String) -> [String] {
        var args: [String] = []
        var current = ""
        var inQuotes = false
        var started = false
        var chars = text.makeIterator()
        while let ch = chars.next() {
            if ch == "\"" {
                inQuotes.toggle()
                started = true
            } else if ch == "\\" && inQuotes {
                // Only \" is an escape; a backslash before anything else stays (Windows paths).
                if let next = chars.next() {
                    if next == "\"" { current.append("\"") }
                    else { current.append("\\"); current.append(next) }
                } else { current.append("\\") }
            } else if (ch == " " || ch == "\t") && !inQuotes {
                if started { args.append(current); current = ""; started = false }
            } else {
                current.append(ch)
                started = true
            }
        }
        if started { args.append(current) }
        return args
    }
}
