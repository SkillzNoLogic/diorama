import SwiftUI

/// "Setup check": what this copy of the app is allowed to do on this device, measured now,
/// with one sentence per problem. Facts: Runtime/InstallCheck; judgement: Models/SetupCheck.
struct SetupCheckView: View {
    @Environment(JITMonitor.self) private var jit
    @Environment(\.dismiss) private var dismiss
    @Environment(\.scenePhase) private var scenePhase
    @State private var items: [SetupItem] = []

    var body: some View {
        List {
            Section {
                ForEach(items) { SetupItemRow(item: $0) }
            } footer: {
                Text("Measured on this device just now. What can't be read here isn't listed.")
            }
            Section {
                Button(jit.jitTestRunning ? "Testing…" : "Run the JIT memory test") { jit.runJITTest() }
                    .disabled(jit.jitTestRunning || !jit.debuggerAttached)
            } footer: {
                Text(jit.debuggerAttached
                     ? "Has the debugger prepare 4 MB, then runs a small piece of generated code in it. Run it before starting a Windows program."
                     : "The test needs an attached debugger: enable JIT first.")
            }
            Section {
                NavigationLink("JIT screen") { JITStatusView(showsDone: false) }
            }
        }
        .navigationTitle("Setup check")
        .navigationBarTitleDisplayMode(.inline)
        .toolbar { ToolbarItem(placement: .confirmationAction) { Button("Done") { dismiss() } } }
        .onAppear(perform: measure)
        .refreshable { measure() }
        .onChange(of: jit.debuggerAttached) { measure() }
        .onChange(of: jit.jitTestOutcome) { measure() }
        .onChange(of: scenePhase) { if scenePhase == .active { measure() } }
    }

    private func measure() {
        jit.refresh()
        items = SetupCheck.items(jit.setupFacts())
    }
}

private struct SetupItemRow: View {
    let item: SetupItem

    private var symbol: (name: String, color: Color) {
        switch item.state {
        case .good: ("checkmark.circle.fill", .green)
        case .attention: ("exclamationmark.triangle.fill", .orange)
        case .information: ("info.circle", .secondary)
        }
    }

    var body: some View {
        Label {
            VStack(alignment: .leading, spacing: 4) {
                LabeledContent(item.title, value: item.value)
                if let fix = item.fix { Text(fix).font(.footnote).foregroundStyle(.secondary) }
            }
        } icon: {
            Image(systemName: symbol.name).foregroundStyle(symbol.color)
        }
        .accessibilityElement(children: .combine)
    }
}

/// The main screen's way in: how many lines need attention.
struct SetupCheckBanner: View {
    @Environment(JITMonitor.self) private var jit
    let open: () -> Void

    private var problems: Int {
        SetupCheck.items(jit.setupFacts()).filter { $0.state == .attention }.count
    }

    var body: some View {
        Button(action: open) {
            Label {
                VStack(alignment: .leading) {
                    Text("Setup check").foregroundStyle(Color.primary)
                    Text(problems == 0 ? "Everything measured is fine" : "\(problems) thing\(problems == 1 ? "" : "s") to look at")
                        .font(.caption).foregroundStyle(.secondary)
                }
            } icon: { Image(systemName: "checklist") }
        }
    }
}
