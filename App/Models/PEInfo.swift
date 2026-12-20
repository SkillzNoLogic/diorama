import Foundation

/// What we can learn about a Windows executable from its PE header without running it.
struct PEInfo: Codable, Hashable {
    enum Machine: String, Codable {
        case x86, x64, arm64, arm64ec, unknown

        var label: String {
            switch self {
            case .x86: "32-bit x86"
            case .x64: "64-bit x64"
            case .arm64: "ARM64"
            case .arm64ec: "ARM64EC"
            case .unknown: "Unknown"
            }
        }

        /// Whether code must go through the x86 → ARM64 translator.
        var needsTranslation: Bool { self == .x86 || self == .x64 }
    }

    enum Subsystem: String, Codable {
        case gui, console, other
        var label: String {
            switch self {
            case .gui: "Windowed"
            case .console: "Console"
            case .other: "Other"
            }
        }
    }

    var machine: Machine
    var subsystem: Subsystem
    var isDotNet: Bool
    /// IMAGE_FILE_DLL: a library, whatever its file name says.
    var isDLL = false

    init(machine: Machine, subsystem: Subsystem, isDotNet: Bool, isDLL: Bool = false) {
        self.machine = machine
        self.subsystem = subsystem
        self.isDotNet = isDotNet
        self.isDLL = isDLL
    }

    enum CodingKeys: String, CodingKey { case machine, subsystem, isDotNet, isDLL }

    init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        machine = (try? c.decode(Machine.self, forKey: .machine)) ?? .unknown
        subsystem = (try? c.decode(Subsystem.self, forKey: .subsystem)) ?? .other
        isDotNet = (try? c.decode(Bool.self, forKey: .isDotNet)) ?? false
        isDLL = (try? c.decode(Bool.self, forKey: .isDLL)) ?? false
    }

    var summary: String {
        [machine.label, subsystem.label, isDotNet ? ".NET" : nil, isDLL ? "DLL" : nil]
            .compactMap { $0 }.joined(separator: " · ")
    }

    enum ParseError: LocalizedError {
        case notPE
        var errorDescription: String? { "Not a Windows executable (missing MZ/PE header)." }
    }

    static func read(from url: URL) throws -> PEInfo {
        let handle = try FileHandle(forReadingFrom: url)
        defer { try? handle.close() }
        // Headers live in the first few KB, unless the DOS stub is unusually large.
        var data = try handle.read(upToCount: 4096) ?? Data()
        if data.count >= 0x40, data[data.startIndex] == 0x4D, data[data.startIndex + 1] == 0x5A {
            let lfanew = Int(data[data.startIndex + 0x3C]) | Int(data[data.startIndex + 0x3D]) << 8
                | Int(data[data.startIndex + 0x3E]) << 16 | Int(data[data.startIndex + 0x3F]) << 24
            let needed = lfanew + 0x200
            if lfanew > 0, needed > data.count, needed <= 16 << 20 {
                try handle.seek(toOffset: 0)
                data = try handle.read(upToCount: needed) ?? data
            }
        }
        return try parse(data)
    }

    static func parse(_ d: Data) throws -> PEInfo {
        func u16(_ o: Int) -> UInt16? {
            guard o >= 0, o + 2 <= d.count else { return nil }
            return UInt16(d[d.startIndex + o]) | UInt16(d[d.startIndex + o + 1]) << 8
        }
        func u32(_ o: Int) -> UInt32? {
            guard let lo = u16(o), let hi = u16(o + 2) else { return nil }
            return UInt32(lo) | UInt32(hi) << 16
        }

        guard u16(0) == 0x5A4D, let lfanew = u32(0x3C).map(Int.init),
              u32(lfanew) == 0x0000_4550 else { throw ParseError.notPE }

        let coff = lfanew + 4
        let machine: Machine = switch u16(coff) {
        case 0x014C: .x86
        case 0x8664: .x64
        case 0xAA64: .arm64
        case 0xA641: .arm64ec
        default: .unknown
        }
        let isDLL = ((u16(coff + 18) ?? 0) & 0x2000) != 0

        let opt = coff + 20
        let magic = u16(opt)
        let subsystem: Subsystem = switch u16(opt + 68) {
        case 2: .gui
        case 3: .console
        default: .other
        }

        // Data directory 14 = CLR runtime header (present for .NET assemblies).
        let dirs = opt + (magic == 0x20B ? 112 : 96)
        let dirCount = u32(opt + (magic == 0x20B ? 108 : 92)) ?? 0
        let isDotNet = dirCount > 14 && (u32(dirs + 14 * 8) ?? 0) != 0

        return PEInfo(machine: machine, subsystem: subsystem, isDotNet: isDotNet, isDLL: isDLL)
    }
}

/// Whether a program can start, given how the app can get executable memory right now.
enum Runnability: Equatable {
    case ready(String)       // expected to start; the text says how it runs
    case warning(String)     // will be started, with a caveat
    case blocked(String)     // can't start in this mode

    var note: String {
        switch self {
        case .ready(let s), .warning(let s), .blocked(let s): s
        }
    }
    var canRun: Bool {
        if case .blocked = self { return false }
        return true
    }
    var isReady: Bool {
        if case .ready = self { return true }
        return false
    }
}

extension PEInfo {
    /// `jitAttached`: a debugger is attached now (JIT). `signedCode`: the bundle has Wine's
    /// modules as signed code, which is what a run without a debugger uses
    /// (docs/m3/signed-dlls.md). Mirrors wi_wine.c setup_jit(). `wineOwn`: the program is one
    /// of Wine's own in C:\windows\system32 with its code in the bundle
    /// (IncludedProgram.isWineOwn): signed native code, so no JIT is needed.
    func runnability(jitAttached: Bool, signedCode: Bool, wineOwn: Bool = false) -> Runnability {
        if isDLL { return .blocked("A library (DLL), not a program.") }
        switch machine {
        case .unknown:
            return .blocked("Not built for a processor WiniOS can run.")
        case .x86:
            return .blocked("32-bit programs aren't supported yet. Look for a 64-bit (x64) version.")
        case .x64:
            if isDotNet { return .warning(".NET program: the .NET runtime (Mono) isn't installed, so it will probably not start.") }
            if jitAttached { return .ready("Runs through Box64 with JIT.") }
            if signedCode { return .warning("No JIT right now: runs in the Box64 interpreter, which is slow.") }
            return .blocked("Needs JIT, and this build has no signed Wine code to run without it.")
        case .arm64, .arm64ec:
            if wineOwn {
                if signedCode || jitAttached { return .ready("Comes with WiniOS: runs at full speed, no JIT needed.") }
                return .blocked("Needs JIT, and this build has no signed Wine code to run without it.")
            }
            if !jitAttached { return .blocked("ARM64 programs need JIT. Enable it on the JIT screen first.") }
            return .warning("ARM64 program: only programs that leave register x18 alone work on iOS.")
        }
    }
}
