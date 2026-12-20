import Foundation

/// Progress of one import, shared between the worker thread and whoever shows it.
final class ImportProgress: @unchecked Sendable {
    enum Phase: String { case preparing, copying, extracting, finishing, scanning }

    struct Snapshot {
        var phase = Phase.preparing
        var filesDone = 0
        var filesTotal = 0
        var bytesDone: Int64 = 0
        var bytesTotal: Int64 = 0
        var currentItem = ""

        /// 0...1 once the totals are known.
        var fraction: Double? {
            if bytesTotal > 0 { return min(1, Double(bytesDone) / Double(bytesTotal)) }
            if filesTotal > 0 { return min(1, Double(filesDone) / Double(filesTotal)) }
            return nil
        }
    }

    private let lock = NSLock()
    private var state = Snapshot()
    private var cancelled = false

    func snapshot() -> Snapshot { lock.withLock { state } }
    func cancel() { lock.withLock { cancelled = true } }
    var isCancelled: Bool { lock.withLock { cancelled } }

    fileprivate func update(_ change: (inout Snapshot) -> Void) { lock.withLock { change(&state) } }
}

/// One runnable file found in an imported folder.
struct FoundExecutable: Identifiable, Hashable {
    var id: String { relativePath }
    /// Relative to drive_c, forward slashes.
    var relativePath: String
    var name: String
    var pe: PEInfo
    var size: Int64
    /// How many folders below the imported folder.
    var depth: Int
    /// The importer's guess at "this is the program, not a helper".
    var suggested: Bool
}

struct ImportResult {
    /// Folder name under C:\Programs.
    var name: String
    /// Relative to drive_c: "Programs/<name>".
    var folderRelativePath: String
    var executables: [FoundExecutable]
    var fileCount: Int
    var byteCount: Int64
    /// Things left out on purpose (symbolic links, unsafe archive paths), for the user.
    var skipped: [String]
}

enum ImportError: LocalizedError, Equatable {
    case notFound(String)
    case unsupported(String)
    case notDownloaded(String)
    case empty
    case noSpace(needed: Int64, available: Int64)
    case exists(String)
    case cancelled
    case failed(String)

    var errorDescription: String? {
        switch self {
        case .notFound(let name): "\(name) can't be read."
        case .unsupported(let name): "\(name) isn't a Windows program (.exe), a folder or a zip archive."
        case .notDownloaded(let name): "\(name) isn't downloaded from iCloud yet. Download the folder in Files, then import it again."
        case .empty: "There are no files in it."
        case .noSpace(let needed, let available):
            "Not enough free space: needs \(ByteCountFormatter.string(fromByteCount: needed, countStyle: .file)), "
                + "\(ByteCountFormatter.string(fromByteCount: available, countStyle: .file)) available."
        case .exists(let name): "C:\\\(WindowsPath.programsFolder)\\\(name) already exists."
        case .cancelled: "Import cancelled."
        case .failed(let why): why
        }
    }
}

/// Copies a picked .exe, folder or .zip into a bottle's `C:\Programs\<name>\` and lists the
/// programs in it. Everything is built in a staging folder next to the prefix and moved into
/// place in one step, so a failed, cancelled or interrupted import leaves nothing behind in
/// C: (leftover staging folders are removed by `cleanStaging`).
enum ProgramImporter {
    enum Kind: String { case exe, folder, zip }
    enum Collision { case fail, replace, keepBoth }

    static func detectKind(of url: URL) throws -> Kind {
        var isDir: ObjCBool = false
        guard FileManager.default.fileExists(atPath: url.path, isDirectory: &isDir) else {
            throw ImportError.notFound(url.lastPathComponent)
        }
        if isDir.boolValue { return .folder }
        if ZipReader.looksLikeZip(url) { return .zip }
        if (try? PEInfo.read(from: url)) != nil { return .exe }
        throw ImportError.unsupported(url.lastPathComponent)
    }

    /// Folder name under C:\Programs for a source: the file or folder name without `.exe` /
    /// `.zip`, made valid for Windows.
    static func suggestedName(for url: URL, kind: Kind) -> String {
        let base = kind == .folder ? url.lastPathComponent : url.deletingPathExtension().lastPathComponent
        return WindowsPath.sanitize(component: base)
    }

    /// `base`, or "base 2", "base 3", … if taken (compared without case, as Windows does).
    static func uniqueName(_ base: String, in folder: URL) -> String {
        let existing = Set(((try? FileManager.default.contentsOfDirectory(atPath: folder.path)) ?? []).map { $0.lowercased() })
        if !existing.contains(base.lowercased()) { return base }
        var n = 2
        while existing.contains("\(base) \(n)".lowercased()) { n += 1 }
        return "\(base) \(n)"
    }

    /// The existing entry in `folder` whose name equals `name` without regard to case.
    static func existingName(_ name: String, in folder: URL) -> String? {
        ((try? FileManager.default.contentsOfDirectory(atPath: folder.path)) ?? [])
            .first { $0.lowercased() == name.lowercased() }
    }

    static func cleanStaging(_ layout: BottleLayout) {
        try? FileManager.default.removeItem(at: layout.importStaging)
    }

    /// Runs the whole import on the calling thread (call it off the main thread).
    /// `name` overrides the folder name; `collision` says what to do if it exists.
    static func importItem(from source: URL, into layout: BottleLayout, name: String? = nil,
                           collision: Collision = .keepBoth,
                           progress: ImportProgress = ImportProgress()) throws -> ImportResult {
        let scoped = source.startAccessingSecurityScopedResource()
        defer { if scoped { source.stopAccessingSecurityScopedResource() } }

        // A coordinated read makes the file provider (iCloud Drive, another app) bring the
        // item up to date and keeps it from changing under the copy.
        var coordinationError: NSError?
        var outcome: Result<ImportResult, Error>?
        NSFileCoordinator(filePresenter: nil).coordinate(readingItemAt: source, options: [], error: &coordinationError) { url in
            outcome = Result { try importCoordinated(from: url, into: layout, name: name, collision: collision, progress: progress) }
        }
        if let outcome { return try outcome.get() }
        throw ImportError.failed(coordinationError?.localizedDescription ?? "\(source.lastPathComponent) can't be read.")
    }

    private static func importCoordinated(from source: URL, into layout: BottleLayout, name: String?,
                                          collision: Collision, progress: ImportProgress) throws -> ImportResult {
        let fm = FileManager.default
        let kind = try detectKind(of: source)
        var finalName = WindowsPath.sanitize(component: name ?? suggestedName(for: source, kind: kind))
        if collision == .fail, existingName(finalName, in: layout.programs) != nil { throw ImportError.exists(finalName) }

        let staging = layout.importStaging.appendingPathComponent(UUID().uuidString, isDirectory: true)
        let payload = staging.appendingPathComponent("payload", isDirectory: true)
        do {
            try fm.createDirectory(at: payload, withIntermediateDirectories: true)
        } catch {
            throw ImportError.failed("Couldn't create a work folder: \(error.localizedDescription)")
        }
        var moved = false
        defer { if !moved { try? fm.removeItem(at: staging) } ; try? removeIfEmpty(layout.importStaging) }

        var skipped: [String] = []
        var fileCount = 0
        var byteCount: Int64 = 0
        do {
            switch kind {
            case .exe:
                let size = Int64((try? source.resourceValues(forKeys: [.fileSizeKey]).fileSize) ?? 0)
                try checkSpace(needed: size, at: layout.folder)
                progress.update { $0.phase = .copying; $0.filesTotal = 1; $0.bytesTotal = size; $0.currentItem = source.lastPathComponent }
                let fileName = WindowsPath.sanitize(component: source.lastPathComponent, fallback: "program.exe")
                try fm.copyItem(at: source, to: payload.appendingPathComponent(fileName))
                fileCount = 1
                byteCount = size
                progress.update { $0.filesDone = 1; $0.bytesDone = size }
            case .folder:
                (fileCount, byteCount) = try copyFolder(source, to: payload, layout: layout, progress: progress, skipped: &skipped)
            case .zip:
                (fileCount, byteCount) = try extractZip(source, to: payload, layout: layout, progress: progress, skipped: &skipped)
            }
        } catch let error as ImportError {
            throw error
        } catch ZipReader.ZipError.cancelled {
            throw ImportError.cancelled
        } catch {
            throw ImportError.failed(error.localizedDescription)
        }
        guard fileCount > 0 else { throw ImportError.empty }
        if progress.isCancelled { throw ImportError.cancelled }

        // Into place. Up to here C: is untouched.
        progress.update { $0.phase = .finishing; $0.currentItem = "" }
        do {
            try fm.createDirectory(at: layout.programs, withIntermediateDirectories: true)
            if let existing = existingName(finalName, in: layout.programs) {
                switch collision {
                case .fail:
                    throw ImportError.exists(finalName)
                case .keepBoth:
                    finalName = uniqueName(finalName, in: layout.programs)
                    try fm.moveItem(at: payload, to: layout.programs.appendingPathComponent(finalName, isDirectory: true))
                case .replace:
                    // Keep the old folder until the new one is in place.
                    let old = layout.programs.appendingPathComponent(existing, isDirectory: true)
                    let parked = staging.appendingPathComponent("replaced", isDirectory: true)
                    try fm.moveItem(at: old, to: parked)
                    do {
                        try fm.moveItem(at: payload, to: layout.programs.appendingPathComponent(finalName, isDirectory: true))
                    } catch {
                        try? fm.moveItem(at: parked, to: old)
                        throw error
                    }
                }
            } else {
                try fm.moveItem(at: payload, to: layout.programs.appendingPathComponent(finalName, isDirectory: true))
            }
        } catch let error as ImportError {
            throw error
        } catch {
            throw ImportError.failed("Couldn't move the files into C:\\\(WindowsPath.programsFolder): \(error.localizedDescription)")
        }
        moved = true
        try? fm.removeItem(at: staging)   // the emptied staging folder, and a replaced old copy

        progress.update { $0.phase = .scanning }
        let relative = WindowsPath.programsFolder + "/" + finalName
        let executables = scanExecutables(inRelativeFolder: relative, layout: layout)
        return ImportResult(name: finalName, folderRelativePath: relative, executables: executables,
                            fileCount: fileCount, byteCount: byteCount, skipped: skipped)
    }

    private static func removeIfEmpty(_ folder: URL) throws {
        if (try FileManager.default.contentsOfDirectory(atPath: folder.path)).isEmpty {
            try FileManager.default.removeItem(at: folder)
        }
    }

    private static func checkSpace(needed: Int64, at url: URL) throws {
        let values = try? url.resourceValues(forKeys: [.volumeAvailableCapacityForImportantUsageKey, .volumeAvailableCapacityKey])
        let important = values?.volumeAvailableCapacityForImportantUsage ?? 0
        let plain = Int64(values?.volumeAvailableCapacity ?? 0)
        let available = max(important, plain)
        // Unknown (0) is not "no space". Keep 64 MB spare for the prefix and the log.
        if available > 0, needed + (64 << 20) > available { throw ImportError.noSpace(needed: needed, available: available) }
    }

    // MARK: folder

    private struct Item { var components: [String]; var url: URL; var size: Int64; var isDirectory: Bool }

    private static func listFolder(_ root: URL, progress: ImportProgress, skipped: inout [String]) throws -> [Item] {
        let fm = FileManager.default
        let keys: [URLResourceKey] = [.isDirectoryKey, .isSymbolicLinkKey, .isRegularFileKey, .fileSizeKey]
        var items: [Item] = []
        var stack: [(URL, [String])] = [(root, [])]
        while let (dir, prefix) = stack.popLast() {
            if progress.isCancelled { throw ImportError.cancelled }
            guard prefix.count < 48 else { skipped.append(prefix.joined(separator: "/") + " (nested too deep)"); continue }
            let children: [URL]
            do {
                children = try fm.contentsOfDirectory(at: dir, includingPropertiesForKeys: keys, options: [])
            } catch {
                throw ImportError.failed("Can't read the folder \(dir.lastPathComponent): \(error.localizedDescription)")
            }
            for child in children.sorted(by: { $0.lastPathComponent < $1.lastPathComponent }) {
                let name = child.lastPathComponent
                if name == ".DS_Store" || name == "__MACOSX" { continue }
                let path = prefix + [name]
                let values = try? child.resourceValues(forKeys: Set(keys))
                if values?.isSymbolicLink == true { skipped.append(path.joined(separator: "/") + " (link)"); continue }
                // iCloud Drive leaves ".name.icloud" stubs for files that aren't on the device.
                if name.hasPrefix("."), name.hasSuffix(".icloud") {
                    throw ImportError.notDownloaded(String(name.dropFirst().dropLast(7)))
                }
                if values?.isDirectory == true {
                    items.append(Item(components: path, url: child, size: 0, isDirectory: true))
                    stack.append((child, path))
                } else if values?.isRegularFile == true {
                    items.append(Item(components: path, url: child, size: Int64(values?.fileSize ?? 0), isDirectory: false))
                } else {
                    skipped.append(path.joined(separator: "/") + " (not a file)")
                }
            }
            progress.update { $0.filesTotal = items.count }
        }
        return items
    }

    private static func copyFolder(_ source: URL, to payload: URL, layout: BottleLayout, progress: ImportProgress,
                                   skipped: inout [String]) throws -> (Int, Int64) {
        let fm = FileManager.default
        progress.update { $0.phase = .preparing; $0.currentItem = source.lastPathComponent }
        let items = try listFolder(source, progress: progress, skipped: &skipped)
        let files = items.filter { !$0.isDirectory }
        let total = files.reduce(Int64(0)) { $0 + $1.size }
        try checkSpace(needed: total, at: layout.folder)
        progress.update { $0.phase = .copying; $0.filesTotal = files.count; $0.bytesTotal = total }

        // Directories first (also the empty ones: programs may expect them).
        for item in items where item.isDirectory {
            try fm.createDirectory(at: item.components.reduce(payload) { $0.appendingPathComponent($1) },
                                   withIntermediateDirectories: true)
        }
        for item in files {
            if progress.isCancelled { throw ImportError.cancelled }
            progress.update { $0.currentItem = item.components.joined(separator: "/") }
            let destination = item.components.reduce(payload) { $0.appendingPathComponent($1) }
            do {
                try fm.copyItem(at: item.url, to: destination)
            } catch {
                throw ImportError.failed("Couldn't copy \(item.components.joined(separator: "/")): \(error.localizedDescription)")
            }
            progress.update { $0.filesDone += 1; $0.bytesDone += item.size }
        }
        return (files.count, total)
    }

    // MARK: zip

    private static func extractZip(_ source: URL, to payload: URL, layout: BottleLayout, progress: ImportProgress,
                                   skipped: inout [String]) throws -> (Int, Int64) {
        let fm = FileManager.default
        progress.update { $0.phase = .preparing; $0.currentItem = source.lastPathComponent }
        let zip = try ZipReader(url: source)

        // What will be written, and where.
        var plan: [(entry: ZipReader.Entry, components: [String])] = []
        for entry in zip.entries {
            if entry.isSymlink { skipped.append(entry.name + " (link)"); continue }
            guard let components = entry.safeComponents else {
                if !entry.name.isEmpty { skipped.append(entry.name + " (unsafe path)") }
                continue
            }
            if components.first == "__MACOSX" || components.last == ".DS_Store" { continue }
            plan.append((entry, components))
        }
        // "app-1.2/…" as the only top-level folder: C:\Programs\<name>\ takes its place.
        let tops = Set(plan.map { $0.components[0] })
        if tops.count == 1, !plan.isEmpty,
           plan.allSatisfy({ $0.components.count > 1 || $0.entry.isDirectory }) {
            plan = plan.compactMap { $0.components.count > 1 ? ($0.entry, Array($0.components.dropFirst())) : nil }
        }

        let files = plan.filter { !$0.entry.isDirectory }
        let total = files.reduce(Int64(0)) { $0 + Int64(clamping: $1.entry.uncompressedSize) }
        try checkSpace(needed: total, at: layout.folder)
        progress.update { $0.phase = .extracting; $0.filesTotal = files.count; $0.bytesTotal = total }

        var written = Set<String>()
        for (entry, components) in plan {
            if progress.isCancelled { throw ImportError.cancelled }
            let destination = components.reduce(payload) { $0.appendingPathComponent($1) }
            if entry.isDirectory {
                try fm.createDirectory(at: destination, withIntermediateDirectories: true)
                continue
            }
            // The same path twice in one archive: the later entry wins, as unzip does.
            let key = components.joined(separator: "/").lowercased()
            if !written.insert(key).inserted { skipped.append(entry.name + " (duplicate, later copy kept)") }
            progress.update { $0.currentItem = components.joined(separator: "/") }
            try fm.createDirectory(at: destination.deletingLastPathComponent(), withIntermediateDirectories: true)
            try zip.extract(entry, to: destination,
                            wrote: { n in progress.update { $0.bytesDone += Int64(n) } },
                            isCancelled: { progress.isCancelled })
            progress.update { $0.filesDone += 1 }
        }
        return (files.count, total)
    }

    // MARK: programs in a folder

    private static let helperWords = ["unins", "setup", "install", "update", "updater", "gup", "crash", "helper",
                                      "redist", "dxsetup", "report", "elevate"]

    /// Every .exe under `drive_c/<relativeFolder>` that has a PE header and isn't a DLL,
    /// the most likely main program first.
    static func scanExecutables(inRelativeFolder relativeFolder: String, layout: BottleLayout,
                                limit: Int = 400) -> [FoundExecutable] {
        let fm = FileManager.default
        let root = layout.unixPath(forRelative: relativeFolder)
        var found: [FoundExecutable] = []
        var stack: [(URL, [String])] = [(root, [])]
        while let (dir, prefix) = stack.popLast(), found.count < limit {
            guard prefix.count <= 12,
                  let children = try? fm.contentsOfDirectory(at: dir, includingPropertiesForKeys: [.isDirectoryKey, .fileSizeKey],
                                                             options: []) else { continue }
            for child in children {
                let values = try? child.resourceValues(forKeys: [.isDirectoryKey, .fileSizeKey])
                if values?.isDirectory == true { stack.append((child, prefix + [child.lastPathComponent])); continue }
                guard child.pathExtension.lowercased() == "exe", let pe = try? PEInfo.read(from: child), !pe.isDLL else { continue }
                let relative = ([relativeFolder] + prefix + [child.lastPathComponent]).joined(separator: "/")
                found.append(FoundExecutable(relativePath: relative, name: child.deletingPathExtension().lastPathComponent,
                                             pe: pe, size: Int64(values?.fileSize ?? 0), depth: prefix.count, suggested: false))
            }
        }
        func isHelper(_ e: FoundExecutable) -> Bool {
            let n = e.name.lowercased()
            return helperWords.contains { n.contains($0) }
        }
        found.sort {
            if $0.depth != $1.depth { return $0.depth < $1.depth }
            if isHelper($0) != isHelper($1) { return !isHelper($0) }
            if ($0.pe.subsystem == .gui) != ($1.pe.subsystem == .gui) { return $0.pe.subsystem == .gui }
            return $0.name.localizedCaseInsensitiveCompare($1.name) == .orderedAscending
        }
        // Suggested: the programs at the shallowest level that has any non-helper.
        let candidates = found.filter { !isHelper($0) }
        if let depth = candidates.map(\.depth).min() {
            for i in found.indices where found[i].depth == depth && !isHelper(found[i]) { found[i].suggested = true }
        } else if !found.isEmpty {
            found[0].suggested = true
        }
        return found
    }

    /// Folders in C:\Programs, sorted by name.
    static func importedFolders(_ layout: BottleLayout) -> [String] {
        let fm = FileManager.default
        return ((try? fm.contentsOfDirectory(at: layout.programs, includingPropertiesForKeys: [.isDirectoryKey], options: [])) ?? [])
            .filter { (try? $0.resourceValues(forKeys: [.isDirectoryKey]).isDirectory) == true }
            .map(\.lastPathComponent)
            .sorted { $0.localizedCaseInsensitiveCompare($1) == .orderedAscending }
    }
}
