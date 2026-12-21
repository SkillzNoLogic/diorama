import SwiftUI

/// One import into a bottle, from the picked URL to the list of programs to add. The copy
/// runs on a background thread (ProgramImporter); this object is what the sheet shows.
@Observable
@MainActor
final class ImportController {
    enum Phase {
        case idle
        case working
        case collision(name: String)          // C:\Programs\<name> exists: ask
        case choosing(ImportResult)
        case failed(String)
    }

    private(set) var phase = Phase.idle
    private(set) var progress = ImportProgress.Snapshot()
    private(set) var sourceName = ""
    /// Relative paths of the programs to add.
    var selection: Set<String> = []

    @ObservationIgnored private var job: ImportProgress?
    @ObservationIgnored private var timer: Timer?
    @ObservationIgnored private var source: URL?
    @ObservationIgnored private var layout: BottleLayout?
    @ObservationIgnored private var bottleID: UUID?

    var isActive: Bool {
        if case .idle = phase { return false }
        return true
    }
    var isWorking: Bool {
        if case .working = phase { return true }
        return false
    }

    /// Starts with "don't touch an existing folder"; if there is one, the sheet asks.
    func start(_ url: URL, bottle: Bottle, store: BottleStore) {
        guard !isWorking else { return }
        source = url
        layout = store.layout(for: bottle)
        bottleID = bottle.id
        sourceName = url.lastPathComponent
        run(collision: .fail)
    }

    func resolveCollision(replace: Bool) { run(collision: replace ? .replace : .keepBoth) }

    private func run(collision: ProgramImporter.Collision) {
        guard let source, let layout else { return }
        let job = ImportProgress()
        self.job = job
        progress = job.snapshot()
        phase = .working
        timer?.invalidate()
        timer = Timer.scheduledTimer(withTimeInterval: 0.1, repeats: true) { [weak self] _ in
            MainActor.assumeIsolated { self?.progress = job.snapshot() }
        }
        DispatchQueue.global(qos: .userInitiated).async {
            let outcome = Result { () throws -> ImportResult in
                // The bottle's Windows files first (a no-op once they are there). This also
                // waits for a template copy that is still running: the import must not
                // create drive_c under it.
                if let error = PrefixPreparer.prepare(prefix: layout.prefix.path) {
                    throw ImportError.failed("Couldn't set up the bottle: \(error)")
                }
                return try ProgramImporter.importItem(from: source, into: layout, collision: collision, progress: job)
            }
            DispatchQueue.main.async { MainActor.assumeIsolated { self.finished(outcome) } }
        }
    }

    private func finished(_ outcome: Result<ImportResult, Error>) {
        timer?.invalidate()
        timer = nil
        job = nil
        switch outcome {
        case .success(let result):
            selection = Set(result.executables.filter(\.suggested).map(\.relativePath))
            phase = .choosing(result)
        case .failure(let error):
            switch error as? ImportError {
            case .exists(let name): phase = .collision(name: name)
            case .cancelled: close()
            default: phase = .failed(error.localizedDescription)
            }
        }
    }

    func cancel() {
        if let job { job.cancel() } else { close() }
    }

    /// Adds the ticked programs to the bottle and closes.
    func confirm(store: BottleStore) {
        if case .choosing(let result) = phase, let bottleID {
            store.addPrograms(result.executables.filter { selection.contains($0.relativePath) }, toBottle: bottleID)
        }
        close()
    }

    /// Shows the programs of a folder that is already in the bottle ("Find programs").
    func choose(fromFolder name: String, bottle: Bottle, store: BottleStore) {
        guard !isActive else { return }
        let layout = store.layout(for: bottle)
        let relative = WindowsPath.programsFolder + "/" + name
        let found = ProgramImporter.scanExecutables(inRelativeFolder: relative, layout: layout)
        let known = Set(bottle.programs.map { $0.relativePath.lowercased() })
        bottleID = bottle.id
        sourceName = name
        selection = Set(found.filter { known.contains($0.relativePath.lowercased()) || $0.suggested }.map(\.relativePath))
        phase = .choosing(ImportResult(name: name, folderRelativePath: relative, executables: found,
                                       fileCount: 0, byteCount: 0, skipped: []))
    }

    func close() {
        timer?.invalidate()
        timer = nil
        job = nil
        source = nil
        phase = .idle
    }
}

struct ImportSheet: View {
    @Environment(BottleStore.self) private var store
    @Environment(JITMonitor.self) private var jit
    @Bindable var controller: ImportController

    var body: some View {
        NavigationStack {
            content
                .navigationTitle(title)
                .navigationBarTitleDisplayMode(.inline)
                .toolbar {
                    ToolbarItem(placement: .cancellationAction) {
                        switch controller.phase {
                        case .working, .collision: Button("Cancel") { controller.cancel() }
                        default: EmptyView()
                        }
                    }
                    ToolbarItem(placement: .confirmationAction) {
                        switch controller.phase {
                        case .choosing(let result):
                            Button(result.executables.isEmpty || controller.selection.isEmpty ? "Done" : "Add") {
                                controller.confirm(store: store)
                            }
                        case .failed:
                            Button("Close") { controller.close() }
                        default:
                            EmptyView()
                        }
                    }
                }
        }
        .interactiveDismissDisabled(controller.isWorking)
    }

    private var title: String {
        switch controller.phase {
        case .choosing: "Programs"
        case .failed: "Import Failed"
        default: "Importing"
        }
    }

    @ViewBuilder private var content: some View {
        switch controller.phase {
        case .idle:
            EmptyView()
        case .working:
            working
        case .collision(let name):
            VStack(spacing: 16) {
                Image(systemName: "folder.badge.questionmark").font(.largeTitle).foregroundStyle(.secondary)
                Text(verbatim: "C:\\\(WindowsPath.programsFolder)\\\(name) already exists").font(.headline).multilineTextAlignment(.center)
                Text("Replacing it deletes everything in that folder, including settings and files the program saved there.")
                    .font(.footnote).foregroundStyle(.secondary).multilineTextAlignment(.center)
                Button("Keep Both") { controller.resolveCollision(replace: false) }.buttonStyle(.borderedProminent)
                Button("Replace", role: .destructive) { controller.resolveCollision(replace: true) }
            }
            .padding(24)
        case .choosing(let result):
            choosing(result)
        case .failed(let message):
            VStack(spacing: 16) {
                Image(systemName: "exclamationmark.triangle").font(.largeTitle).foregroundStyle(.orange)
                Text(message).multilineTextAlignment(.center)
                Text("Nothing was added to the bottle.").font(.footnote).foregroundStyle(.secondary)
            }
            .padding(24)
        }
    }

    private var working: some View {
        let p = controller.progress
        return VStack(spacing: 14) {
            Text(controller.sourceName).font(.headline).lineLimit(2).multilineTextAlignment(.center)
            if let fraction = p.fraction {
                ProgressView(value: fraction)
            } else {
                ProgressView()
            }
            Text(statusLine(p)).font(.footnote).foregroundStyle(.secondary)
            Text(p.currentItem).font(.caption2.monospaced()).foregroundStyle(.tertiary)
                .lineLimit(1).truncationMode(.middle)
        }
        .padding(24)
    }

    private func statusLine(_ p: ImportProgress.Snapshot) -> String {
        let verb = switch p.phase {
        case .preparing: "Reading"
        case .copying: "Copying"
        case .extracting: "Unpacking"
        case .finishing: "Finishing"
        case .scanning: "Looking for programs"
        }
        guard p.filesTotal > 0, p.phase == .copying || p.phase == .extracting else { return verb + "…" }
        let bytes = ByteCountFormatter.string(fromByteCount: p.bytesDone, countStyle: .file)
        let total = ByteCountFormatter.string(fromByteCount: p.bytesTotal, countStyle: .file)
        return "\(verb) \(p.filesDone) of \(p.filesTotal) files · \(bytes) of \(total)"
    }

    private func choosing(_ result: ImportResult) -> some View {
        List {
            if result.executables.isEmpty {
                Section {
                    Text("No Windows programs (.exe) were found.").foregroundStyle(.secondary)
                } footer: {
                    Text(verbatim: "The files are in C:\\\(WindowsPath.programsFolder)\\\(result.name).")
                }
            } else {
                Section {
                    ForEach(result.executables) { exe in
                        Button { toggle(exe) } label: { row(exe) }.buttonStyle(.plain)
                    }
                } header: {
                    Text("Add to the bottle's programs")
                } footer: {
                    Text(summary(result))
                }
            }
            if !result.skipped.isEmpty {
                Section("Left out (\(result.skipped.count))") {
                    ForEach(result.skipped.prefix(50), id: \.self) { Text($0).font(.caption.monospaced()) }
                }
            }
        }
    }

    private func summary(_ result: ImportResult) -> String {
        let place = "C:\\\(WindowsPath.programsFolder)\\\(result.name)"
        guard result.fileCount > 0 else { return place }
        let size = ByteCountFormatter.string(fromByteCount: result.byteCount, countStyle: .file)
        return "\(result.fileCount) file\(result.fileCount == 1 ? "" : "s"), \(size), in \(place)."
    }

    private func toggle(_ exe: FoundExecutable) {
        if controller.selection.contains(exe.relativePath) { controller.selection.remove(exe.relativePath) }
        else { controller.selection.insert(exe.relativePath) }
    }

    private func row(_ exe: FoundExecutable) -> some View {
        let state = exe.pe.runnability(jitAttached: jit.debuggerAttached, signedCode: Runtime.hasSignedCode, dotNet: Runtime.hasDotNet)
        return HStack(alignment: .top, spacing: 12) {
            Image(systemName: controller.selection.contains(exe.relativePath) ? "checkmark.circle.fill" : "circle")
                .foregroundStyle(controller.selection.contains(exe.relativePath) ? Color.accentColor : Color.secondary)
                .font(.title3)
            VStack(alignment: .leading, spacing: 3) {
                Text(exe.name).font(.headline)
                Text(exe.pe.summary).font(.caption).foregroundStyle(.secondary)
                RunnabilityLabel(state: state)
                Text(WindowsPath.windows(fromRelative: exe.relativePath))
                    .font(.caption2.monospaced()).foregroundStyle(.tertiary).lineLimit(2)
            }
            Spacer(minLength: 0)
        }
        .contentShape(Rectangle())
    }
}

/// "Can it run right now", in one line.
struct RunnabilityLabel: View {
    let state: Runnability

    var body: some View {
        switch state {
        case .ready(let note):
            Label(note, systemImage: "checkmark.circle").font(.caption).foregroundStyle(.green)
        case .warning(let note):
            Label(note, systemImage: "exclamationmark.triangle").font(.caption).foregroundStyle(.orange)
        case .blocked(let note):
            Label(note, systemImage: "nosign").font(.caption).foregroundStyle(.red)
        }
    }
}
