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
    /// The program's own Box64 settings, as typed ("BOX64_DYNAREC_BIGBLOCK=3 ..."), on top of
    /// the built-in profile (PerformanceProfiles in PerformanceProfile.swift). nil: none.
    var box64Settings: String?

    init(name: String, relativePath: String, pe: PEInfo? = nil, arguments: String? = nil) {
        self.name = name
        self.relativePath = relativePath
        self.pe = pe
        self.arguments = arguments
    }

    var windowsPath: String { WindowsPath.windows(fromRelative: relativePath) }
}

/// Wine's own accessory programs. The bundle has them as signed native ARM64 code
/// (scripts/dll-sets/accessories.txt), every bottle has them in C:\windows\system32, and they
/// are the only ARM64 programs that run without JIT: the first thing to try in a new bottle.
struct IncludedProgram: Identifiable, Hashable {
    /// File name in C:\windows\system32 and in the bundle, e.g. `winemine.exe`.
    var file: String
    var name: String
    var summary: String
    /// Display for programs that can't use the automatic one (0 = automatic, as in RunOptions).
    var scale: Double = 0
    var dpi = 0

    var id: String { file }
    var relativePath: String { Self.systemFolder + "/" + file }

    static let systemFolder = "windows/system32"
    /// Where the bundle (WiniOS.app) keeps Wine's ARM64 Windows modules.
    static let bundleFolder = "wine/lib/wine/aarch64-windows"

    static let all: [IncludedProgram] = [
        IncludedProgram(file: "notepad.exe", name: "Notepad", summary: "A plain text editor."),
        IncludedProgram(file: "wordpad.exe", name: "WordPad", summary: "A word processor for formatted text."),
        // Draws fixed-size bitmaps: at the automatic 200 % on native pixels it would be a
        // stamp in a corner. One Windows pixel per point instead.
        IncludedProgram(file: "winemine.exe", name: "Minesweeper", summary: "The classic game. Tap opens a square, a long press flags it.",
                        scale: 1, dpi: 96),
        IncludedProgram(file: "winefile.exe", name: "File Manager", summary: "Browse the files on the bottle's drives."),
        IncludedProgram(file: "regedit.exe", name: "Registry Editor", summary: "View and change this bottle's Windows registry."),
        IncludedProgram(file: "taskmgr.exe", name: "Task Manager", summary: "See what is running in Windows."),
        IncludedProgram(file: "winecfg.exe", name: "Wine Configuration", summary: "Windows version, drives and other Wine settings."),
        IncludedProgram(file: "clock.exe", name: "Clock", summary: "An analogue or digital clock."),
        IncludedProgram(file: "control.exe", name: "Control Panel", summary: "Wine's control panel."),
    ]

    /// The lowercased file name if the path (relative to drive_c, either slash, any case) is
    /// a file directly in C:\windows\system32.
    static func systemFileName(ofRelativePath relative: String) -> String? {
        let parts = relative.replacingOccurrences(of: "\\", with: "/").split(separator: "/").map { $0.lowercased() }
        guard parts.count == 3, parts[0] == "windows", parts[1] == "system32", !parts[2].isEmpty else { return nil }
        return parts[2]
    }

    /// The rule for "runs without JIT although it is ARM64": the program is one of Wine's
    /// own, i.e. it is in C:\windows\system32 and the bundle has a module of the same name.
    /// `bundleHas` is asked with the lowercased file name (Runtime.bundleHasWindowsProgram).
    static func isWineOwn(relativePath: String, bundleHas: (String) -> Bool) -> Bool {
        guard let file = systemFileName(ofRelativePath: relativePath) else { return false }
        return bundleHas(file)
    }

    static func entry(forRelativePath relative: String) -> IncludedProgram? {
        guard let file = systemFileName(ofRelativePath: relative) else { return nil }
        return all.first { $0.file == file }
    }

    /// The entries the bundle really has, in the table's order.
    static func available(bundleHas: (String) -> Bool) -> [IncludedProgram] {
        all.filter { bundleHas($0.file) }
    }

    /// Scale and DPI for a run of the program at `relative`: what was asked for (a launch
    /// argument), else the entry's own display, else automatic (0, 0).
    static func display(forRelativePath relative: String, scale: Double, dpi: Int) -> (scale: Double, dpi: Int) {
        guard scale == 0, dpi == 0, let entry = entry(forRelativePath: relative) else { return (scale, dpi) }
        return (entry.scale, entry.dpi)
    }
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

    /// Wine's name for it, as the "Version" value under HKCU\Software\Wine wants it. nil:
    /// Wine's default (Windows 10), which is no value at all. The prefix is 64-bit, and
    /// Wine's 64-bit Windows XP is "winxp64".
    var wineName: String? {
        switch self {
        case .win11: "win11"
        case .win10: nil
        case .win7: "win7"
        case .winxp: "winxp64"
        }
    }
}

/// Edits of a Wine registry file (user.reg) as text, for the one setting the app writes
/// itself: Wine can't run regedit before the program (one Windows process per launch), and
/// before Wine starts nothing has the file open.
///
/// The format: a key is a header line `[Software\\Wine] 1797752454` (backslashes doubled,
/// then a Unix time), optionally a `#time=...` line, value lines such as `"Version"="win7"`,
/// and a blank line. Only the lines of that one key are touched; every other byte stays.
enum WineRegistryText {
    enum Change: Equatable {
        case unchanged               // the file already says so
        case written(String)         // the new text, with the value set
        case removed(String)         // the new text, with the value gone (default)
    }

    static let wineKeyHeader = "[software\\\\wine]"      // lowercased, as it is in the file

    /// Sets `"Version"` under `[Software\\Wine]` to `version` (Wine's name), or removes it
    /// for nil. `now`: Unix time for the header of a key that has to be created.
    static func setWineVersion(in text: String, to version: String?, now: Int) -> Change {
        // "\n" as separator on purpose: a "\r" in front of it stays part of its line.
        var lines = text.components(separatedBy: "\n")
        func content(_ i: Int) -> String { lines[i].hasSuffix("\r") ? String(lines[i].dropLast()) : lines[i] }
        func isHeader(_ i: Int) -> Bool { content(i).hasPrefix("[") }

        let key = lines.indices.first { i in
            let line = content(i).lowercased()
            guard line.hasPrefix(wineKeyHeader) else { return false }
            let rest = line.dropFirst(wineKeyHeader.count)      // nothing, or " <time>": not a subkey
            return rest.isEmpty || rest.hasPrefix(" ")
        }
        guard let key else {
            guard let version else { return .unchanged }
            while let last = lines.last, last.isEmpty || last == "\r" { lines.removeLast() }
            lines += ["", "[Software\\\\Wine] \(now)", "\"Version\"=\"\(version)\"", "", ""]
            return .written(lines.joined(separator: "\n"))
        }
        let end = lines.indices.first { $0 > key && isHeader($0) } ?? lines.count
        let values = (key + 1 ..< end).filter { content($0).lowercased().hasPrefix("\"version\"=") }
        guard let version else {
            guard !values.isEmpty else { return .unchanged }
            for i in values.reversed() { lines.remove(at: i) }
            return .removed(lines.joined(separator: "\n"))
        }
        let wanted = "\"Version\"=\"\(version)\""
        if let first = values.first {
            let same = content(first).dropFirst("\"version\"=".count) == "\"\(version)\""
            if same, values.count == 1 { return .unchanged }
            lines[first] = wanted + (lines[first].hasSuffix("\r") ? "\r" : "")
            for i in values.dropFirst().reversed() { lines.remove(at: i) }
        } else {
            // After the header and its "#time=" line, before the key's other values.
            var at = key + 1
            while at < end, content(at).hasPrefix("#") { at += 1 }
            lines.insert(wanted + (lines[key].hasSuffix("\r") ? "\r" : ""), at: at)
            // The key was the file's last line, with no line end: give the value one.
            if at == lines.count - 1 { lines.append("") }
        }
        return .written(lines.joined(separator: "\n"))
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
