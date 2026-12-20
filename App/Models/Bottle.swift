import Foundation

/// A Windows program installed into a bottle.
struct WinProgram: Codable, Identifiable, Hashable {
    var id = UUID()
    var name: String
    /// Path relative to the bottle's drive_c, Windows-style folders kept as-is.
    var relativePath: String
    var pe: PEInfo?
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

/// A bottle is an isolated Wine prefix (its own C: drive and registry),
/// the same idea as a CrossOver bottle.
struct Bottle: Codable, Identifiable, Hashable {
    var id = UUID()
    var name: String
    var windowsVersion: WindowsVersion = .win10
    var createdAt = Date()
    var programs: [WinProgram] = []
}
