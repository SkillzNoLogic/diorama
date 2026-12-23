import SwiftUI

struct JITBanner: View {
    @Environment(JITMonitor.self) private var jit
    var body: some View {
        Label {
            VStack(alignment: .leading) {
                Text(jit.available ? "JIT available" : "JIT not enabled")
                Text(jit.debuggerAttached ? "Debugger attached"
                     : jit.poolReady ? "Memory is prepared, no debugger needed"
                     : Runtime.hasSignedCode ? "Programs run in the slow mode. Tap for setup and tests"
                     : "Tap for setup steps")
                    .font(.caption).foregroundStyle(.secondary)
            }
        } icon: {
            Image(systemName: jit.available ? "bolt.fill" : "bolt.slash")
                .foregroundStyle(jit.available ? .green : .orange)
        }
    }
}

/// JIT status, and the checks that can be run on the phone without a Mac.
struct JITStatusView: View {
    /// Off when pushed from the setup check, which has a back button.
    var showsDone = true
    @Environment(JITMonitor.self) private var jit
    @Environment(\.dismiss) private var dismiss
    @State private var runNote: String?
    @State private var runStarted = false
    @State private var logs: [DiagnosticLogs] = []
    @AppStorage(JITMethod.key) private var savedMethod = JITMethod.stikDebug
    @AppStorage(RunStarter.jitPoolKey) private var letDebuggerGo = false

    private var method: JITMethod { JITMethod.hasHelper ? savedMethod : .stikDebug }

    private var attachedText: String {
        jit.debuggerAttached ? "Yes" : jit.wasDebugged ? "No (was attached, has left)" : "No"
    }

    private var modeText: String {
        if jit.debuggerAttached { return "JIT" }
        if jit.poolReady { return "JIT from prepared memory (x64 programs)" }
        return Runtime.hasSignedCode ? "No JIT (interpreter)" : "Can't run programs"
    }

    var body: some View {
        List {
            Section {
                LabeledContent("Debugger attached", value: attachedText)
                LabeledContent("Programs start with", value: modeText)
                LabeledContent("Code-sign flags", value: String(format: "0x%08X", jit.codesignFlags))
                if !jit.debuggerAttached {
                    Button(method == .stikDebug ? "Enable JIT via StikDebug" : "Enable JIT") { jit.requestJIT() }
                        .disabled(method == .builtIn && (BuiltInJIT.shared.isWorking || BuiltInJIT.unavailable != nil))
                }
                if method == .stikDebug, let note = jit.stikDebugNote { Text(note).font(.footnote).foregroundStyle(.secondary) }
            } header: { Text("Status") } footer: {
                Text("Updates by itself. Without a debugger only Diorama's own signed code runs: x86 programs go through the slow interpreter, and ARM64 programs you import can't start.")
            }

            Section {
                Toggle("Let the debugger go", isOn: $letDebuggerGo)
            } footer: {
                Text("Experimental. Sets aside all memory for translated code before a program starts, then the debugger leaves. Uses about 110 MB more memory, with Steam about 500 MB. ARM64 programs you import keep the debugger. Applies from the next start of a program.")
            }

            if JITMethod.hasHelper { Section {
                Picker("JIT method", selection: $savedMethod) {
                    ForEach(JITMethod.allCases) { Text($0.label).tag($0) }
                }
            } footer: {
                if method == .builtIn { Text("Not yet proven on a device. If it doesn't work, switch back to StikDebug.") }
            } }
            if method == .builtIn { BuiltInJITSection() }

            Section {
                Button(jit.jitTestRunning ? "Testing…" : "JIT test") { jit.runJITTest() }
                    .disabled(jit.jitTestRunning || runStarted)
                if let result = jit.jitTest { Text(result).font(.footnote) }
                Button("Run hello (ARM64)") { runHello("hello-aarch64-64k.exe") }.disabled(runStarted || jit.jitTestRunning)
                Button("Run hello (x64)") { runHello("hello-x86_64.exe") }.disabled(runStarted || jit.jitTestRunning)
                if let runNote { Text(runNote).font(.footnote) }
            } header: { Text("Run diagnostics") } footer: {
                Text("The JIT test only runs generated code when a debugger is attached and has prepared the memory. The hello programs print one line. When a Windows program exits it calls exit(), which closes Diorama: reopen it and look at Last run. Logs are kept in Documents (selftest.txt, wine.log; Files app or devicectl).")
            }

            Section(runStarted ? "This run" : "Last run") {
                if logs.isEmpty {
                    Text("No logs yet.").foregroundStyle(.secondary)
                }
                ForEach(logs) { log in
                    VStack(alignment: .leading, spacing: 4) {
                        Text("\(log.name) · \(log.date.formatted(date: .abbreviated, time: .standard))")
                            .font(.caption).foregroundStyle(.secondary)
                        Text(log.tail).font(.system(size: 10, design: .monospaced)).textSelection(.enabled)
                    }
                }
            }

            Section("Why JIT is needed") {
                Text("The x86 translator generates code as it runs, and Windows programs aren't signed by Apple. iOS only lets a sideloaded app run such code while a debugger is attached.")
                if method == .stikDebug { Text("1. Install StikDebug and pair it with this device.\n2. Tap Enable JIT via StikDebug above, or open StikDebug and enable JIT for Diorama (script: universal.js).\n3. Come back here. Debugger attached should say Yes.") }
            }
        }
        .navigationTitle("JIT")
        .toolbar { if showsDone { Button("Done") { dismiss() } } }
        .onAppear {
            jit.refresh()
            logs = DiagnosticLogs.read()
        }
        .task {
            // Follow the logs of a run started here; the previous run's logs don't change.
            while !Task.isCancelled {
                try? await Task.sleep(for: .seconds(1))
                guard runStarted || jit.jitTestRunning || jit.jitTest != nil else { continue }
                let current = DiagnosticLogs.read()
                if current != logs { logs = current }
                // A run that failed before Wine touched the process can be tried again.
                if runStarted && !DiagnosticReport.isBusy && !wi_wine_launch_started() { runStarted = false }
            }
        }
    }

    private func runHello(_ exe: String) {
        guard Runtime.isInstalled else { runNote = "This build has no Wine runtime bundled (scripts/stage-all.sh)."; return }
        jit.refresh()
        // A fresh prefix and a small code cache: the same run as the Mac's device test.
        guard DiagnosticReport.startInApp(["-wine-hello", "-wine-fresh", "-wine-jit-mb=8", "-wine-exe=\(exe)"]) else {
            runNote = "Another diagnostic run is in progress."
            return
        }
        runStarted = true
        runNote = "Started \(exe) \(jit.debuggerAttached ? "with JIT" : "without JIT"). If it works, Diorama closes by itself; reopen it and look at Last run. If it is still open after a minute, see the log below."
    }
}

/// Tails of the diagnostic logs in Documents, for the "Last run" section.
struct DiagnosticLogs: Identifiable, Equatable {
    let name: String
    let date: Date
    let tail: String
    var id: String { name }

    static func read() -> [DiagnosticLogs] {
        [(DiagnosticReport.out, 12), (DiagnosticReport.wineLog, 24)].compactMap { url, lines in
            guard let handle = try? FileHandle(forReadingFrom: url) else { return nil }
            defer { try? handle.close() }
            let size = (try? handle.seekToEnd()) ?? 0
            try? handle.seek(toOffset: size > 6000 ? size - 6000 : 0)
            let text = String(decoding: (try? handle.readToEnd()) ?? Data(), as: UTF8.self)
            let date = (try? url.resourceValues(forKeys: [.contentModificationDateKey]).contentModificationDate) ?? .distantPast
            let tail = text.split(separator: "\n", omittingEmptySubsequences: true).suffix(lines).joined(separator: "\n")
            return DiagnosticLogs(name: url.lastPathComponent, date: date, tail: tail.isEmpty ? "(empty)" : tail)
        }
    }
}
