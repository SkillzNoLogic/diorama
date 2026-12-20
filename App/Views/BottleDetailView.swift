import SwiftUI
import UniformTypeIdentifiers

struct BottleDetailView: View {
    @Environment(BottleStore.self) private var store
    @Environment(JITMonitor.self) private var jit
    @Environment(WineSession.self) private var session
    let bottle: Bottle
    @State private var importing = false
    @State private var launchMessage: String?

    private var exeTypes: [UTType] {
        ["exe", "com"].compactMap { UTType(filenameExtension: $0) } + [.data]
    }

    var body: some View {
        List {
            Section("Programs") {
                if bottle.programs.isEmpty {
                    Text("Import a Windows .exe to add it to this bottle.").foregroundStyle(.secondary)
                }
                ForEach(bottle.programs) { program in
                    HStack {
                        VStack(alignment: .leading, spacing: 4) {
                            Text(program.name).font(.headline)
                            if let pe = program.pe {
                                Text([pe.machine.label, pe.subsystem.label, pe.isDotNet ? ".NET" : nil]
                                        .compactMap { $0 }.joined(separator: " · "))
                                    .font(.caption).foregroundStyle(.secondary)
                            }
                            Text("C:\\" + program.relativePath.replacingOccurrences(of: "/", with: "\\"))
                                .font(.caption2.monospaced()).foregroundStyle(.tertiary)
                        }
                        Spacer()
                        Button("Run") { run(program) }.buttonStyle(.borderedProminent)
                    }
                    .swipeActions { Button("Remove", role: .destructive) { store.removeProgram(program, from: bottle) } }
                }
            }
            Section("Bottle") {
                LabeledContent("Windows version", value: bottle.windowsVersion.label)
                LabeledContent("Created", value: bottle.createdAt.formatted(date: .abbreviated, time: .shortened))
                LabeledContent("Wine runtime", value: Runtime.isInstalled ? "Installed" : "Not built yet")
            }
        }
        .navigationTitle(bottle.name)
        .toolbar {
            Button { importing = true } label: { Label("Import .exe", systemImage: "square.and.arrow.down") }
        }
        .fileImporter(isPresented: $importing, allowedContentTypes: exeTypes, allowsMultipleSelection: true) { result in
            if case .success(let urls) = result {
                for url in urls {
                    // Re-read the bottle each time so multiple imports don't overwrite each other.
                    if let current = store.bottles.first(where: { $0.id == bottle.id }) {
                        store.importExecutable(from: url, into: current)
                    }
                }
            }
        }
        .alert("Can't run yet", isPresented: Binding(get: { launchMessage != nil },
                                                     set: { if !$0 { launchMessage = nil } })) {
            Button("OK") {}
        } message: { Text(launchMessage ?? "") }
    }

    private func run(_ program: WinProgram) {
        jit.refresh()
        guard jit.debuggerAttached else {
            launchMessage = "JIT isn't enabled. Open StikDebug (or your JIT enabler), enable JIT for WiniOS, then try again."
            return
        }
        guard Runtime.isInstalled else {
            launchMessage = "This build has no Wine runtime bundled (scripts/stage-wine-runtime.sh)."
            return
        }
        guard session.canStart else {
            launchMessage = "A Windows program already ran in this session. Close and reopen WiniOS to run another one."
            return
        }
        // The desktop screen takes over; Wine boots once that view knows its size.
        let windowsPath = "C:\\" + program.relativePath.replacingOccurrences(of: "/", with: "\\")
        session.begin(WineLaunchRequest(prefix: store.prefix(for: bottle).path, program: windowsPath))
    }
}
