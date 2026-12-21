import Foundation
import Observation

/// Bottles on disk (BottleLayout):
///   Application Support/Bottles/<uuid>/bottle.json
///   Application Support/Bottles/<uuid>/prefix/              the Wine prefix, made from the bundled template
///   Application Support/Bottles/<uuid>/prefix/drive_c/Programs/<name>/   imported programs
///   Application Support/Bottles/<uuid>/logs/run-*.log       one Wine log per run
///   Application Support/Bottles/<uuid>/last-run.json, last-run.events    RunRecord
@Observable
@MainActor
final class BottleStore {
    static let shared = BottleStore()

    private(set) var bottles: [Bottle] = []
    /// The most recent run of each bottle (RunTracker keeps it current).
    private(set) var lastRuns: [UUID: RunRecord] = [:]
    /// Bottles whose Windows files are being set up right now.
    private(set) var preparing: Set<UUID> = []
    var lastError: String?

    private let root: URL
    private let fm = FileManager.default
    static let logsToKeep = 12

    init() {
        let support = fm.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
        root = support.appendingPathComponent("Bottles", isDirectory: true)
        try? fm.createDirectory(at: root, withIntermediateDirectories: true)
        load()
    }

    func layout(for bottle: Bottle) -> BottleLayout { layout(forID: bottle.id) }
    func layout(forID id: UUID) -> BottleLayout {
        BottleLayout(folder: root.appendingPathComponent(id.uuidString, isDirectory: true))
    }
    func folder(for bottle: Bottle) -> URL { layout(for: bottle).folder }
    func prefix(for bottle: Bottle) -> URL { layout(for: bottle).prefix }
    func driveC(for bottle: Bottle) -> URL { layout(for: bottle).driveC }

    func bottle(withID id: UUID) -> Bottle? { bottles.first { $0.id == id } }

    /// By UUID, or by name without regard to case (launch arguments).
    func bottle(matching text: String) -> Bottle? {
        if let id = UUID(uuidString: text), let b = bottle(withID: id) { return b }
        return bottles.first { $0.name.caseInsensitiveCompare(text) == .orderedSame }
    }

    func load() {
        let dirs = (try? fm.contentsOfDirectory(at: root, includingPropertiesForKeys: nil)) ?? []
        let dec = JSONDecoder()
        dec.dateDecodingStrategy = .iso8601
        bottles = dirs.compactMap { dir in
            guard let data = try? Data(contentsOf: dir.appendingPathComponent("bottle.json")) else { return nil }
            return try? dec.decode(Bottle.self, from: data)
        }
        .sorted { $0.createdAt < $1.createdAt }
        var runs: [UUID: RunRecord] = [:]
        for bottle in bottles {
            let layout = layout(for: bottle)
            // An import that died with the app left its work folder behind.
            ProgramImporter.cleanStaging(layout)
            if let record = RunRecord.load(from: layout.lastRun) { runs[bottle.id] = record }
        }
        lastRuns = runs
    }

    /// Creates the bottle and starts copying the Windows files into it in the background
    /// (`preparing` says when that is going on). A run started meanwhile waits for it.
    @discardableResult
    func create(name: String, version: WindowsVersion) -> Bottle? {
        let bottle = Bottle(name: name, windowsVersion: version)
        do {
            try save(bottle)
            bottles.append(bottle)
        } catch {
            lastError = "Couldn't create bottle: \(error.localizedDescription)"
            return nil
        }
        preparePrefix(for: bottle)
        return bottle
    }

    /// Makes sure the bottle has a complete Wine prefix (template copy on first use; a few
    /// file checks afterwards). Asynchronous; errors go to `lastError`.
    func preparePrefix(for bottle: Bottle, completion: ((String?) -> Void)? = nil) {
        let prefix = layout(for: bottle).prefix.path
        let id = bottle.id
        preparing.insert(id)
        PrefixPreparer.prepareInBackground(prefix: prefix) { [weak self] error in
            guard let self else { return }
            self.preparing.remove(id)
            if let error { self.lastError = "Couldn't set up \(bottle.name): \(error)" }
            completion?(error)
        }
    }

    func isPrefixReady(_ bottle: Bottle) -> Bool { layout(for: bottle).prefixIsReady }

    /// A bottle whose program is running in this process can't lose its files.
    private func isInUse(_ bottle: Bottle) -> Bool {
        let session = WineSession.shared
        guard session.isRunning, session.request?.record?.bottleID == bottle.id else { return false }
        lastError = "\(session.request?.title ?? "A program") is running in \(bottle.name). End the session first."
        return true
    }

    func delete(_ bottle: Bottle) {
        guard !isInUse(bottle) else { return }
        try? fm.removeItem(at: folder(for: bottle))
        bottles.removeAll { $0.id == bottle.id }
        lastRuns[bottle.id] = nil
    }

    // MARK: programs

    /// Adds the chosen programs of an import to the bottle's list (again = updated in place).
    func addPrograms(_ found: [FoundExecutable], toBottle id: UUID) {
        guard var bottle = bottle(withID: id) else { return }
        for exe in found {
            if let i = bottle.programs.firstIndex(where: { $0.relativePath.caseInsensitiveCompare(exe.relativePath) == .orderedSame }) {
                bottle.programs[i].pe = exe.pe
                bottle.programs[i].relativePath = exe.relativePath
            } else {
                bottle.programs.append(WinProgram(name: exe.name, relativePath: exe.relativePath, pe: exe.pe))
            }
        }
        commit(bottle)
    }

    /// Finds the program for a path relative to drive_c, adding it to the list if the file
    /// exists and is a program. Used by launch arguments.
    func program(atRelativePath relative: String, inBottle id: UUID) -> WinProgram? {
        guard let bottle = bottle(withID: id) else { return nil }
        if let known = bottle.programs.first(where: { $0.relativePath.caseInsensitiveCompare(relative) == .orderedSame }) {
            return known
        }
        let url = layout(for: bottle).unixPath(forRelative: relative)
        guard let pe = try? PEInfo.read(from: url) else { return nil }
        let exe = FoundExecutable(relativePath: relative, name: url.deletingPathExtension().lastPathComponent,
                                  pe: pe, size: 0, depth: 0, suggested: true)
        addPrograms([exe], toBottle: id)
        return self.bottle(withID: id)?.programs.first { $0.relativePath == relative }
    }

    func removeProgram(_ program: WinProgram, from bottle: Bottle) {
        guard var updated = self.bottle(withID: bottle.id) else { return }
        updated.programs.removeAll { $0.id == program.id }
        commit(updated)
    }

    func setArguments(_ text: String, for program: WinProgram, in bottle: Bottle) {
        guard var updated = self.bottle(withID: bottle.id),
              let i = updated.programs.firstIndex(where: { $0.id == program.id }) else { return }
        let trimmed = text.trimmingCharacters(in: .whitespaces)
        updated.programs[i].arguments = trimmed.isEmpty ? nil : trimmed
        commit(updated)
    }

    /// Used from the next run on (PerformanceProfiles). Empty text: none.
    func setBox64Settings(_ text: String, for program: WinProgram, in bottle: Bottle) {
        guard var updated = self.bottle(withID: bottle.id),
              let i = updated.programs.firstIndex(where: { $0.id == program.id }) else { return }
        let trimmed = text.trimmingCharacters(in: .whitespacesAndNewlines)
        updated.programs[i].box64Settings = trimmed.isEmpty ? nil : trimmed
        commit(updated)
    }

    /// Applied to the bottle's registry at the next run (WindowsVersionSetting).
    func setWindowsVersion(_ version: WindowsVersion, for bottle: Bottle) {
        guard var updated = self.bottle(withID: bottle.id), updated.windowsVersion != version else { return }
        updated.windowsVersion = version
        commit(updated)
    }

    func setScreen(_ screen: ScreenMode, for bottle: Bottle) {
        guard var updated = self.bottle(withID: bottle.id), updated.screen != screen else { return }
        updated.screen = screen
        commit(updated)
    }

    /// Deletes C:\Programs\<name> and the programs that live in it.
    func deleteImportedFolder(_ name: String, from bottle: Bottle) {
        guard var updated = self.bottle(withID: bottle.id), !isInUse(bottle) else { return }
        let layout = layout(for: bottle)
        do {
            try fm.removeItem(at: layout.programs.appendingPathComponent(name, isDirectory: true))
        } catch {
            lastError = "Couldn't delete \(name): \(error.localizedDescription)"
            return
        }
        let prefix = (WindowsPath.programsFolder + "/" + name + "/").lowercased()
        updated.programs.removeAll { $0.relativePath.lowercased().hasPrefix(prefix) }
        commit(updated)
    }

    func update(_ bottle: Bottle) throws {
        try save(bottle)
        if let i = bottles.firstIndex(where: { $0.id == bottle.id }) { bottles[i] = bottle }
    }

    private func commit(_ bottle: Bottle) {
        do { try update(bottle) } catch { lastError = "Couldn't save \(bottle.name): \(error.localizedDescription)" }
    }

    private func save(_ bottle: Bottle) throws {
        let enc = JSONEncoder()
        enc.outputFormatting = [.prettyPrinted, .sortedKeys]
        enc.dateEncodingStrategy = .iso8601
        try fm.createDirectory(at: folder(for: bottle), withIntermediateDirectories: true)
        try enc.encode(bottle).write(to: layout(for: bottle).manifest, options: .atomic)
    }

    // MARK: runs and logs

    func setLastRun(_ record: RunRecord) {
        lastRuns[record.bottleID] = record
        try? record.save(to: layout(forID: record.bottleID).lastRun)
    }

    func markLastRunSeen(_ bottle: Bottle) {
        guard var record = lastRuns[bottle.id], record.isResolved, !record.seen else { return }
        record.seen = true
        setLastRun(record)
    }

    /// A new log file path in the bottle's logs folder; the oldest logs beyond
    /// `logsToKeep` are deleted.
    func newLogURL(for bottle: Bottle, date: Date = Date()) -> URL {
        let logs = layout(for: bottle).logs
        try? fm.createDirectory(at: logs, withIntermediateDirectories: true)
        let old = logFiles(for: bottle)
        for url in old.dropFirst(Self.logsToKeep - 1) { try? fm.removeItem(at: url) }
        let format = DateFormatter()
        format.locale = Locale(identifier: "en_US_POSIX")
        format.dateFormat = "yyyyMMdd-HHmmss"
        return logs.appendingPathComponent("run-\(format.string(from: date)).log")
    }

    /// Newest first.
    func logFiles(for bottle: Bottle) -> [URL] {
        let logs = layout(for: bottle).logs
        return ((try? fm.contentsOfDirectory(at: logs, includingPropertiesForKeys: nil)) ?? [])
            .filter { $0.pathExtension == "log" }
            .sorted { $0.lastPathComponent > $1.lastPathComponent }
    }

    func logURL(for record: RunRecord) -> URL? {
        guard let file = record.logFile else { return nil }
        let url = layout(forID: record.bottleID).logs.appendingPathComponent(file)
        return fm.fileExists(atPath: url.path) ? url : nil
    }
}

/// Prefix creation, one at a time: bottle creation and a launch may both ask for the same
/// prefix, and wi_wine_prepare_prefix keeps its error text in one global buffer.
enum PrefixPreparer {
    private static let queue = DispatchQueue(label: "dev.winios.prefix-preparer", qos: .userInitiated)

    /// Blocks until the prefix is complete. Returns an error message, or nil.
    nonisolated static func prepare(prefix: String) -> String? {
        queue.sync {
            let fm = FileManager.default
            // Written after a complete template copy. Without it, a prefix folder is what an
            // interrupted copy left: make wi_wine_prepare_prefix start over (no drive_c yet)
            // or fill in what is missing (drive_c, with the user's programs, stays).
            let marker = prefix + "/.winios-prepared"
            if !fm.fileExists(atPath: marker), fm.fileExists(atPath: prefix) {
                if fm.fileExists(atPath: prefix + "/drive_c") {
                    for reg in ["system.reg", "user.reg", "userdef.reg"] { try? fm.removeItem(atPath: prefix + "/" + reg) }
                } else {
                    try? fm.removeItem(atPath: prefix)
                }
            }
            guard wi_wine_prepare_prefix(prefix, nil, nil) == 0 else { return String(cString: wi_wine_error()) }
            if !fm.fileExists(atPath: marker) { fm.createFile(atPath: marker, contents: Data()) }
            return nil
        }
    }

    @MainActor
    static func prepareInBackground(prefix: String, completion: @escaping @MainActor (String?) -> Void) {
        DispatchQueue.global(qos: .userInitiated).async {
            let error = prepare(prefix: prefix)
            DispatchQueue.main.async { MainActor.assumeIsolated { completion(error) } }
        }
    }
}
