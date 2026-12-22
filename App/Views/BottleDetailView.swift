import SwiftUI
import UniformTypeIdentifiers

struct BottleDetailView: View {
    @Environment(BottleStore.self) private var store
    @Environment(JITMonitor.self) private var jit
    @Environment(WineSession.self) private var session
    let bottle: Bottle

    private enum Picking { case file, folder }
    @State private var picking = Picking.file
    @State private var showPicker = false
    @State private var importer = ImportController()
    @State private var launchMessage: String?
    @State private var editingArguments: WinProgram?
    @State private var argumentsText = ""
    @State private var folderToDelete: String?
    @State private var confirmEnd = false
    @State private var showLogs = false
    @State private var ranUIHook = false

    private var fileTypes: [UTType] {
        // .data lets every file be picked: an .exe is not always labelled as one by the
        // provider, and the importer looks at the contents anyway.
        [UTType(filenameExtension: "exe")].compactMap { $0 } + [.zip, .data]
    }

    private var isRunningHere: Bool { session.isRunning && session.request?.record?.bottleID == bottle.id }

    var body: some View {
        List {
            if isRunningHere { runningSection }
            if let record = store.lastRuns[bottle.id], record.isResolved {
                LastRunSection(bottle: bottle, record: record)
            }
            programsSection
            includedSection
            foldersSection
            screenSection
            bottleSection
        }
        .navigationTitle(bottle.name)
        .navigationDestination(isPresented: $showLogs) { LogListView(bottle: bottle).environment(store) }
        .onAppear(perform: runUIHook)
        .toolbar {
            Menu {
                Button { pick(.file) } label: { Label("Program or Zip Archive…", systemImage: "doc.zipper") }
                Button { pick(.folder) } label: { Label("Folder…", systemImage: "folder") }
            } label: { Label("Import", systemImage: "square.and.arrow.down") }
        }
        .fileImporter(isPresented: $showPicker, allowedContentTypes: picking == .folder ? [.folder] : fileTypes,
                      allowsMultipleSelection: false) { result in
            switch result {
            case .success(let urls):
                if let url = urls.first { importer.start(url, bottle: bottle, store: store) }
            case .failure(let error):
                store.lastError = "Couldn't open the file picker: \(error.localizedDescription)"
            }
        }
        .sheet(isPresented: Binding(get: { importer.isActive }, set: { if !$0 { importer.cancel() } })) {
            // A sheet presented from a pushed screen doesn't get the app's environment by
            // itself (seen as a crash on first use): hand it over.
            ImportSheet(controller: importer).environment(store).environment(jit)
        }
        .alert("Can't run yet", isPresented: Binding(get: { launchMessage != nil },
                                                     set: { if !$0 { launchMessage = nil } })) {
            Button("OK") {}
        } message: { Text(launchMessage ?? "") }
        .alert("Arguments", isPresented: Binding(get: { editingArguments != nil },
                                                 set: { if !$0 { editingArguments = nil } })) {
            TextField("Arguments", text: $argumentsText)
                .textInputAutocapitalization(.never)
                .autocorrectionDisabled()
            Button("Save") {
                if let program = editingArguments { store.setArguments(argumentsText, for: program, in: bottle) }
            }
            Button("Cancel", role: .cancel) {}
        } message: {
            Text("Passed to \(editingArguments?.name ?? "the program") every time it starts. Use double quotes around an argument with spaces.")
        }
        .confirmationDialog("Delete \(folderToDelete ?? "")?", isPresented: Binding(get: { folderToDelete != nil },
                                                                                  set: { if !$0 { folderToDelete = nil } }),
                            titleVisibility: .visible) {
            Button("Delete Folder", role: .destructive) {
                if let name = folderToDelete { store.deleteImportedFolder(name, from: bottle) }
            }
            Button("Cancel", role: .cancel) {}
        } message: {
            Text(verbatim: "Deletes C:\\\(WindowsPath.programsFolder)\\\(folderToDelete ?? "") with everything in it, and its programs from the list.")
        }
        .confirmationDialog("End \(session.request?.title ?? "the program")?", isPresented: $confirmEnd, titleVisibility: .visible) {
            Button("End Session", role: .destructive) { session.endSession() }
            Button("Cancel", role: .cancel) {}
        } message: {
            Text(wi_wine_slot_count() > 1 ? "The Windows program stops at once and unsaved changes are lost."
                 : "The Windows program stops at once and unsaved changes are lost. Diorama closes with it: one Windows session per app launch.")
        }
    }

    // MARK: sections

    private var runningSection: some View {
        Section("Running now") {
            Button { session.showDesktop() } label: {
                Label("Show \(session.request?.title ?? "the Desktop")", systemImage: "display")
            }
            .disabled(session.state != .running)
            Button(role: .destructive) { confirmEnd = true } label: { Label("End Session…", systemImage: "power") }
        }
    }

    /// Wine's own accessories that this build has: nothing to import, no JIT needed.
    @ViewBuilder private var includedSection: some View {
        let programs = Runtime.includedPrograms
        if !programs.isEmpty {
            Section {
                ForEach(programs) { program in
                    let state = program.pe.map { Runtime.runnability(of: $0, relativePath: program.relativePath, jitAttached: jit.debuggerAttached) }
                    HStack {
                        VStack(alignment: .leading, spacing: 4) {
                            Text(program.name).font(.headline)
                            if let entry = IncludedProgram.entry(forRelativePath: program.relativePath) {
                                Text(entry.summary).font(.caption).foregroundStyle(.secondary)
                            }
                            // Only when something is in the way: "runs at full speed" is the caption's job.
                            if let state, !state.isReady { RunnabilityLabel(state: state) }
                        }
                        Spacer()
                        Button("Run") { run(program) }
                            .buttonStyle(.bordered)
                            .disabled(state?.canRun == false)
                    }
                }
            } header: {
                Text("Included programs")
            } footer: {
                Text("These come with Diorama and run at full speed without JIT.")
            }
        }
    }

    private var programsSection: some View {
        Section {
            if bottle.programs.isEmpty {
                Text("Import a Windows program: a single .exe, a folder with the program in it, or a .zip of that folder.")
                    .foregroundStyle(.secondary)
            }
            ForEach(bottle.programs) { program in
                let state = program.pe.map { Runtime.runnability(of: $0, relativePath: program.relativePath, jitAttached: jit.debuggerAttached) }
                HStack {
                    VStack(alignment: .leading, spacing: 4) {
                        Text(program.name).font(.headline)
                        if let pe = program.pe {
                            Text(pe.summary).font(.caption).foregroundStyle(.secondary)
                        }
                        if let state { RunnabilityLabel(state: state) }
                        Text(program.windowsPath + (program.arguments.map { " " + $0 } ?? ""))
                            .font(.caption2.monospaced()).foregroundStyle(.tertiary)
                    }
                    Spacer()
                    Button("Run") { run(program) }
                        .buttonStyle(.borderedProminent)
                        .disabled(state?.canRun == false)
                }
                .swipeActions {
                    Button("Remove", role: .destructive) { store.removeProgram(program, from: bottle) }
                    Button("Arguments") { editArguments(program) }.tint(.indigo)
                }
                .contextMenu {
                    Button { editArguments(program) } label: { Label("Arguments…", systemImage: "terminal") }
                    Button(role: .destructive) { store.removeProgram(program, from: bottle) } label: {
                        Label("Remove from List", systemImage: "minus.circle")
                    }
                }
            }
        } header: {
            Text("Programs")
        } footer: {
            if !bottle.programs.isEmpty {
                Text("One Windows program runs per app launch. When it ends, Diorama closes; open it again to see how the run went.")
            }
        }
    }

    @ViewBuilder private var foldersSection: some View {
        let folders = ProgramImporter.importedFolders(store.layout(for: bottle))
        if !folders.isEmpty {
            Section {
                ForEach(folders, id: \.self) { name in
                    Button { importer.choose(fromFolder: name, bottle: bottle, store: store) } label: {
                        Label {
                            VStack(alignment: .leading) {
                                Text(name).foregroundStyle(.primary)
                                Text("Find programs in it").font(.caption).foregroundStyle(.secondary)
                            }
                        } icon: { Image(systemName: "folder") }
                    }
                    .swipeActions { Button("Delete", role: .destructive) { folderToDelete = name } }
                }
            } header: {
                Text(verbatim: "Imported into C:\\\(WindowsPath.programsFolder)")
            }
        }
    }

    private var screenSection: some View {
        Section {
            Picker("Desktop size", selection: Binding(get: { bottle.screen },
                                                      set: { store.setScreen($0, for: bottle) })) {
                ForEach(screenChoices, id: \.self) { Text($0.label).tag($0) }
            }
        } header: {
            Text("Screen")
        } footer: {
            Text(screenNote)
        }
    }

    private var screenChoices: [ScreenMode] {
        ScreenMode.presets.contains(bottle.screen) ? ScreenMode.presets : ScreenMode.presets + [bottle.screen]
    }

    private var screenNote: String {
        switch bottle.screen {
        case .fit: "The Windows desktop fills the screen held upright, pixel for pixel, with Windows text and controls enlarged (200 % on an iPhone) so they can be read and tapped."
        case .fitLandscape: "The screen turns to landscape and the Windows desktop fills it, pixel for pixel, with Windows text and controls enlarged (200 % on an iPhone)."
        case .fixed(let w, let h): "A \(w) × \(h) desktop, scaled down to fit" + (w > h ? " with the screen turned to landscape." : ".") + " Text gets small; taps land where you see them."
        }
    }

    private var bottleSection: some View {
        Section("Bottle") {
            Picker("Windows version", selection: Binding(get: { bottle.windowsVersion },
                                                         set: { store.setWindowsVersion($0, for: bottle) })) {
                ForEach(WindowsVersion.allCases) { Text($0.label).tag($0) }
            }
            Text("The version Windows programs are told. A change applies from the next run.")
                .font(.caption).foregroundStyle(.secondary)
            LabeledContent("Created", value: bottle.createdAt.formatted(date: .abbreviated, time: .shortened))
            LabeledContent("Wine runtime", value: Runtime.isInstalled ? "Installed" : "Not built yet")
            LabeledContent("Windows files") {
                if store.preparing.contains(bottle.id) {
                    HStack(spacing: 8) { ProgressView(); Text("Setting up…") }
                } else if store.isPrefixReady(bottle) {
                    Text("Ready")
                } else if Runtime.isInstalled {
                    Button("Set Up Now") { store.preparePrefix(for: bottle) }
                } else {
                    Text("Needs the Wine runtime")
                }
            }
            Button { showLogs = true } label: {
                HStack {
                    Text("Logs").foregroundStyle(.primary)
                    Spacer()
                    Image(systemName: "chevron.right").font(.footnote.weight(.semibold)).foregroundStyle(.tertiary)
                }
            }
        }
    }

    // MARK: actions

    /// -ui-show=logs / import:<path> (UIHook.swift), once.
    private func runUIHook() {
        guard !ranUIHook else { return }
        ranUIHook = true
        guard UIHook.show != nil else { return }
        UIHook.afterFirstTransition {
            if UIHook.show == "logs" { showLogs = true }
            if let source = UIHook.importSource { importer.start(source, bottle: bottle, store: store) }
        }
    }

    private func pick(_ what: Picking) {
        picking = what
        showPicker = true
    }

    private func editArguments(_ program: WinProgram) {
        argumentsText = program.arguments ?? ""
        editingArguments = program
    }

    private func run(_ program: WinProgram) {
        // The desktop screen takes over; Wine boots once that view knows its size.
        launchMessage = RunStarter.start(program, in: bottle)
    }
}
