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

    enum ParseError: LocalizedError {
        case notPE
        var errorDescription: String? { "Not a Windows executable (missing MZ/PE header)." }
    }

    static func read(from url: URL) throws -> PEInfo {
        let handle = try FileHandle(forReadingFrom: url)
        defer { try? handle.close() }
        // Headers live in the first few KB.
        let data = try handle.read(upToCount: 4096) ?? Data()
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

        return PEInfo(machine: machine, subsystem: subsystem, isDotNet: isDotNet)
    }
}
