import SwiftUI

struct JITBanner: View {
    @Environment(JITMonitor.self) private var jit
    var body: some View {
        Label {
            VStack(alignment: .leading) {
                Text(jit.debuggerAttached ? "JIT available" : "JIT not enabled")
                Text(jit.debuggerAttached ? "Debugger attached" : "Tap for setup steps")
                    .font(.caption).foregroundStyle(.secondary)
            }
        } icon: {
            Image(systemName: jit.debuggerAttached ? "bolt.fill" : "bolt.slash")
                .foregroundStyle(jit.debuggerAttached ? .green : .orange)
        }
    }
}

struct JITStatusView: View {
    @Environment(JITMonitor.self) private var jit
    @Environment(\.dismiss) private var dismiss

    var body: some View {
        List {
            Section("Status") {
                LabeledContent("Debugger attached", value: jit.debuggerAttached ? "Yes" : "No")
                LabeledContent("Code-sign flags", value: String(format: "0x%08X", jit.codesignFlags))
                LabeledContent("Page size", value: "\(getpagesize() / 1024) KB")
                Button("Refresh") { jit.refresh() }
            }
            Section {
                Button("Run JIT self-test") { jit.runSelfTest() }
                if let result = jit.selfTest { Text(result) }
            } header: { Text("Self-test") } footer: {
                Text("Writes a tiny ARM64 function to memory and runs it. On some newer devices this can close the app even with a debugger attached. That's useful to know too.")
            }
            Section("Why JIT is needed") {
                Text("Windows programs and Wine's DLLs aren't signed by Apple, and the x86 translator generates code as it runs. iOS only lets a sideloaded app run such code while a debugger is attached.")
                Text("1. Install StikDebug (or another JIT enabler) and pair it with this device.\n2. Open it and enable JIT for WiniOS.\n3. Come back here. The status above should say Yes.")
            }
        }
        .navigationTitle("JIT")
        .toolbar { Button("Done") { dismiss() } }
    }
}
