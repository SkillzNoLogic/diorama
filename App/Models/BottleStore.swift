import Foundation
import Observation

/// Bottles on disk:
///   Application Support/Bottles/<uuid>/bottle.json
///   Application Support/Bottles/<uuid>/prefix/drive_c/...   (the Wine prefix)
@Observable
@MainActor
final class BottleStore {
    private(set) var bottles: [Bottle] = []
    var lastError: String?

    private let root: URL
    private let fm = FileManager.default

    init() {
        let support = fm.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
        root = support.appendingPathComponent("Bottles", isDirectory: true)
        try? fm.createDirectory(at: root, withIntermediateDirectories: true)
        load()
    }

    func folder(for bottle: Bottle) -> URL { root.appendingPathComponent(bottle.id.uuidString, isDirectory: true) }
    func prefix(for bottle: Bottle) -> URL { folder(for: bottle).appendingPathComponent("prefix", isDirectory: true) }
    func driveC(for bottle: Bottle) -> URL { prefix(for: bottle).appendingPathComponent("drive_c", isDirectory: true) }

    func load() {
        let dirs = (try? fm.contentsOfDirectory(at: root, includingPropertiesForKeys: nil)) ?? []
        let dec = JSONDecoder()
        dec.dateDecodingStrategy = .iso8601
        bottles = dirs.compactMap { dir in
            guard let data = try? Data(contentsOf: dir.appendingPathComponent("bottle.json")) else { return nil }
            return try? dec.decode(Bottle.self, from: data)
        }
        .sorted { $0.createdAt < $1.createdAt }
    }

    @discardableResult
    func create(name: String, version: WindowsVersion) -> Bottle? {
        let bottle = Bottle(name: name, windowsVersion: version)
        do {
            // Skeleton of a Windows C: drive. wineboot fills in the rest on first run.
            let c = driveC(for: bottle)
            for sub in ["windows/system32", "windows/syswow64", "Program Files",
                        "Program Files (x86)", "users/Public", "users/winios"] {
                try fm.createDirectory(at: c.appendingPathComponent(sub), withIntermediateDirectories: true)
            }
            try save(bottle)
            bottles.append(bottle)
            return bottle
        } catch {
            lastError = "Couldn't create bottle: \(error.localizedDescription)"
            return nil
        }
    }

    func delete(_ bottle: Bottle) {
        try? fm.removeItem(at: folder(for: bottle))
        bottles.removeAll { $0.id == bottle.id }
    }

    /// Copies a picked .exe into the bottle and records it as a program.
    func importExecutable(from source: URL, into bottle: Bottle) {
        let scoped = source.startAccessingSecurityScopedResource()
        defer { if scoped { source.stopAccessingSecurityScopedResource() } }

        do {
            let pe = try PEInfo.read(from: source)
            let baseName = source.deletingPathExtension().lastPathComponent
            let relDir = "Program Files/\(baseName)"
            let destDir = driveC(for: bottle).appendingPathComponent(relDir, isDirectory: true)
            try fm.createDirectory(at: destDir, withIntermediateDirectories: true)
            let dest = destDir.appendingPathComponent(source.lastPathComponent)
            if fm.fileExists(atPath: dest.path) { try fm.removeItem(at: dest) }
            try fm.copyItem(at: source, to: dest)

            var updated = bottle
            updated.programs.removeAll { $0.relativePath == "\(relDir)/\(source.lastPathComponent)" }
            updated.programs.append(WinProgram(name: baseName,
                                               relativePath: "\(relDir)/\(source.lastPathComponent)",
                                               pe: pe))
            try update(updated)
        } catch {
            lastError = "Couldn't import \(source.lastPathComponent): \(error.localizedDescription)"
        }
    }

    func removeProgram(_ program: WinProgram, from bottle: Bottle) {
        var updated = bottle
        updated.programs.removeAll { $0.id == program.id }
        try? update(updated)
    }

    func update(_ bottle: Bottle) throws {
        try save(bottle)
        if let i = bottles.firstIndex(where: { $0.id == bottle.id }) { bottles[i] = bottle }
    }

    private func save(_ bottle: Bottle) throws {
        let enc = JSONEncoder()
        enc.outputFormatting = [.prettyPrinted, .sortedKeys]
        enc.dateEncodingStrategy = .iso8601
        try fm.createDirectory(at: folder(for: bottle), withIntermediateDirectories: true)
        try enc.encode(bottle).write(to: folder(for: bottle).appendingPathComponent("bottle.json"), options: .atomic)
    }
}
