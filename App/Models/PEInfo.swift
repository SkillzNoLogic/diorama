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
    /// Flags of a .NET program's CLR header (COMIMAGE_FLAGS_*); nil when not .NET, or when
    /// the record predates them (imported with an older WiniOS).
    var corFlags: UInt32?

    init(machine: Machine, subsystem: Subsystem, isDotNet: Bool, isDLL: Bool = false, corFlags: UInt32? = nil) {
        self.machine = machine
        self.subsystem = subsystem
        self.isDotNet = isDotNet
        self.isDLL = isDLL
        self.corFlags = corFlags
    }

    enum CodingKeys: String, CodingKey { case machine, subsystem, isDotNet, isDLL, corFlags }

    static let corILOnly: UInt32 = 0x1            // COMIMAGE_FLAGS_ILONLY: no native code
    static let cor32BitRequired: UInt32 = 0x2     // COMIMAGE_FLAGS_32BITREQUIRED ("x86" target)
    static let cor32BitPreferred: UInt32 = 0x2_0000  // COMIMAGE_FLAGS_32BITPREFERRED, always with 32BITREQUIRED

    /// What kind of process a .NET program becomes in Wine (docs/m4/dotnet.md section 4).
    enum DotNetTarget: Equatable {
        case notDotNet
        /// PE32+ (x64, ARM64): a 64-bit process like any other program of that machine.
        case native
        /// IL-only PE32 without "32-bit required" ("Any CPU"): Wine runs it as an x86-64
        /// process (server/mapping.c ComPlusNativeReady).
        case anyCPU
        /// "Any CPU, prefer 32-bit" (the default of Visual Studio 2012 and later for programs):
        /// flags 32BITREQUIRED | 32BITPREFERRED, which Windows and Wine run as a 32-bit process.
        case prefers32Bit
        /// PE32 marked "32-bit required" ("x86"), or with native 32-bit code (mixed mode).
        case x86Only
        /// PE32 .NET program whose CLR flags weren't recorded (imported with an older WiniOS).
        case unknown32
    }

    var dotNetTarget: DotNetTarget {
        guard isDotNet else { return .notDotNet }
        guard machine == .x86 else { return .native }
        guard let f = corFlags else { return .unknown32 }
        if f & Self.corILOnly == 0 { return .x86Only }
        if f & Self.cor32BitRequired != 0 { return f & Self.cor32BitPreferred != 0 ? .prefers32Bit : .x86Only }
        return .anyCPU
    }

    /// The machine the process runs as: x64 for an AnyCPU .NET program, else `machine`.
    var processMachine: Machine {
        if case .anyCPU = dotNetTarget { return .x64 }
        return machine
    }

    init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        machine = (try? c.decode(Machine.self, forKey: .machine)) ?? .unknown
        subsystem = (try? c.decode(Subsystem.self, forKey: .subsystem)) ?? .other
        isDotNet = (try? c.decode(Bool.self, forKey: .isDotNet)) ?? false
        isDLL = (try? c.decode(Bool.self, forKey: .isDLL)) ?? false
        corFlags = try? c.decode(UInt32.self, forKey: .corFlags)
    }

    var summary: String {
        let arch: String = switch dotNetTarget {
        case .anyCPU: "Any CPU (runs as 64-bit)"
        case .x86Only: "32-bit x86 only"
        case .prefers32Bit: "Any CPU, prefers 32-bit"
        default: machine.label
        }
        return [arch, subsystem.label, isDotNet ? ".NET" : nil, isDLL ? "DLL" : nil]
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
        var info = try parse(data)
        // The CLR header is in a section, usually within the first KB; read it if it wasn't.
        if info.isDotNet, info.corFlags == nil, let off = corFlagsOffset(in: data), off >= data.count, off < 64 << 20 {
            try handle.seek(toOffset: UInt64(off))
            if let f = try handle.read(upToCount: 4), f.count == 4 {
                info.corFlags = UInt32(f[f.startIndex]) | UInt32(f[f.startIndex + 1]) << 8
                    | UInt32(f[f.startIndex + 2]) << 16 | UInt32(f[f.startIndex + 3]) << 24
            }
        }
        return info
    }

    /// File offset of the Flags field of the CLR header, from the headers in `d`.
    static func corFlagsOffset(in d: Data) -> Int? {
        func u16(_ o: Int) -> Int? {
            guard o >= 0, o + 2 <= d.count else { return nil }
            return Int(d[d.startIndex + o]) | Int(d[d.startIndex + o + 1]) << 8
        }
        func u32(_ o: Int) -> Int? {
            guard let lo = u16(o), let hi = u16(o + 2) else { return nil }
            return lo | hi << 16
        }
        guard let lfanew = u32(0x3C), let nsec = u16(lfanew + 6), let optSize = u16(lfanew + 20) else { return nil }
        let opt = lfanew + 24
        guard let magic = u16(opt) else { return nil }
        let dirs = opt + (magic == 0x20B ? 112 : 96)
        guard let dirCount = u32(opt + (magic == 0x20B ? 108 : 92)), dirCount > 14,
              let rva = u32(dirs + 14 * 8), rva != 0 else { return nil }
        let sections = opt + optSize
        for i in 0 ..< min(nsec, 96) {
            let s = sections + 40 * i
            guard let vsize = u32(s + 8), let va = u32(s + 12), let rawSize = u32(s + 16), let raw = u32(s + 20) else { return nil }
            if rva >= va, rva < va + max(vsize, rawSize) { return raw + (rva - va) + 16 }
        }
        return nil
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
        let corFlags = isDotNet ? corFlagsOffset(in: d).flatMap { u32($0) } : nil

        return PEInfo(machine: machine, subsystem: subsystem, isDotNet: isDotNet, isDLL: isDLL, corFlags: corFlags)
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
    /// (IncludedProgram.isWineOwn): signed native code, so no JIT is needed. `dotNet`: the
    /// bundle has Wine Mono, the .NET runtime (Runtime.hasDotNet, docs/m4/dotnet.md).
    func runnability(jitAttached: Bool, signedCode: Bool, wineOwn: Bool = false, dotNet: Bool = false) -> Runnability {
        if isDLL { return .blocked("A library (DLL), not a program.") }
        switch dotNetTarget {
        case .x86Only:
            return .blocked("32-bit .NET program (built for x86 only): 32-bit programs aren't supported yet.")
        case .prefers32Bit:
            return .blocked(".NET program set to \"prefer 32-bit\": Windows runs it as a 32-bit program, and 32-bit programs aren't supported yet.")
        case .unknown32:
            return .blocked("32-bit .NET program, or one added by an older Diorama: add it again to check whether it can run as 64-bit.")
        case .notDotNet, .native, .anyCPU:
            break
        }
        if isDotNet, machine == .arm64 || machine == .arm64ec {
            return .blocked(".NET program built for ARM64 only: Diorama runs .NET programs as x64. Look for the x64 or \"Any CPU\" version.")
        }
        if isDotNet, processMachine == .x64 {
            // Wine Mono is x86-64 code: it runs through Box64 whatever the program's own target.
            guard dotNet else { return .blocked(".NET program: this build of Diorama has no .NET runtime (Wine Mono).") }
            if !jitAttached && !signedCode { return .blocked("Needs JIT, and this build has no signed Wine code to run without it.") }
            return jitAttached ? .ready(".NET program: runs through Wine Mono and Box64 with JIT.")
                               : .warning(".NET program: runs through Wine Mono without JIT, in the Box64 interpreter (slow).")
        }
        switch machine {
        case .unknown:
            return .blocked("Not built for a processor Diorama can run.")
        case .x86:
            return .blocked("32-bit programs aren't supported yet. Look for a 64-bit (x64) version.")
        case .x64:
            if jitAttached { return .ready("Runs through Box64 with JIT.") }
            if signedCode { return .warning("No JIT right now: runs in the Box64 interpreter, which is slow.") }
            return .blocked("Needs JIT, and this build has no signed Wine code to run without it.")
        case .arm64, .arm64ec:
            if wineOwn {
                if signedCode || jitAttached { return .ready("Comes with Diorama: runs at full speed, no JIT needed.") }
                return .blocked("Needs JIT, and this build has no signed Wine code to run without it.")
            }
            if !jitAttached { return .blocked("ARM64 programs need JIT. Enable it on the JIT screen first.") }
            return .warning("ARM64 program: only programs that leave register x18 alone work on iOS.")
        }
    }
}
